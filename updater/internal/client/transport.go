package client

import (
	"context"
	"crypto/tls"
	"crypto/x509"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"runtime"
	"strings"
	"syscall"
	"time"
)

const tlsFailure = "TLS handshake failed"

var errProxyConnect = errors.New("proxy connection failed")

func updateTransport() *http.Transport {
	t := http.DefaultTransport.(*http.Transport).Clone()
	t.Proxy = proxyForCheck(systemProxy)
	t.ResponseHeaderTimeout = 30 * time.Second
	t.OnProxyConnectResponse = func(_ context.Context, _ *url.URL, _ *http.Request, resp *http.Response) error {
		if resp.StatusCode != http.StatusOK {
			return errProxyConnect
		}
		return nil
	}
	return t
}

// Never surface the original error. Even nested errors can contain the
// private mirror address, credentials or arbitrary proxy response text.
func classifyTransportError(err error) string {
	var op *net.OpError
	var dns *net.DNSError
	var timeout interface{ Timeout() bool }
	var cert *tls.CertificateVerificationError
	var record tls.RecordHeaderError
	var alert tls.AlertError
	var unknown x509.UnknownAuthorityError
	var host x509.HostnameError
	var invalid x509.CertificateInvalidError
	switch {
	case errors.Is(err, context.Canceled):
		return "request canceled"
	case errors.Is(err, errProxyConnect) || (errors.As(err, &op) && (op.Op == "proxyconnect" || op.Op == "socks connect")):
		return "proxy connection failed"
	case errors.Is(err, context.DeadlineExceeded) || (errors.As(err, &timeout) && timeout.Timeout()):
		return "timed out"
	case errors.As(err, &dns):
		return "DNS lookup failed"
	case errors.Is(err, http.ErrSchemeMismatch), errors.As(err, &cert), errors.As(err, &record), errors.As(err, &alert),
		errors.As(err, &unknown), errors.As(err, &host), errors.As(err, &invalid),
		op != nil && (op.Op == "remote error" || op.Op == "local error"):
		return tlsFailure
	case errors.Is(err, syscall.ECONNREFUSED), runtime.GOOS == "windows" && errors.Is(err, syscall.Errno(10061)): // WSAECONNREFUSED
		return "connection refused"
	case errors.Is(err, syscall.ECONNRESET), runtime.GOOS == "windows" && errors.Is(err, syscall.Errno(10054)): // WSAECONNRESET
		return "connection reset"
	case errors.Is(err, io.ErrUnexpectedEOF), errors.Is(err, io.EOF):
		return "unexpected EOF"
	default:
		return "request failed"
	}
}

type transient struct{ error }

// A single budget covers both getting headers and reading the body.
func retryTransfer(ctx context.Context, transfer func() error) error {
	for attempt := 1; ; attempt++ {
		if err := ctx.Err(); err != nil {
			return err
		}
		err := transfer()
		if ctx.Err() != nil {
			return ctx.Err()
		}
		retry, ok := err.(transient)
		if !ok {
			return err
		}
		if attempt == 3 {
			return retry.error
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-time.After(time.Duration(attempt) * 200 * time.Millisecond):
		}
	}
}

func transferError(action, relPath string, cause error) error {
	kind := classifyTransportError(cause)
	err := fmt.Errorf("%s %s: %s", action, relPath, kind)
	if kind == tlsFailure || errors.Is(cause, context.Canceled) {
		return err
	}
	return transient{err}
}

func getReleaseFile(ctx context.Context, client *http.Client, baseURL, relPath string, allowInsecure bool, offset int64, etag string) (*http.Response, error) {
	if err := validateBaseURL(baseURL, allowInsecure); err != nil {
		return nil, err
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, strings.TrimRight(baseURL, "/")+"/"+relPath, nil)
	if err != nil {
		return nil, fmt.Errorf("GET %s: invalid request", relPath)
	}
	if relPath == "latest.json" {
		req.Header.Set("Cache-Control", "no-cache")
	} else {
		// Byte offsets and the signed digest refer to the unencoded artifact.
		req.Header.Set("Accept-Encoding", "identity")
		if offset > 0 {
			req.Header.Set("Range", fmt.Sprintf("bytes=%d-", offset))
			if etag != "" {
				req.Header.Set("If-Range", etag)
			}
		}
	}
	resp, err := client.Do(req)
	if err != nil {
		// A redirect refused by CheckRedirect returns both a response and
		// an error. Keep it terminal without exposing the redirect target.
		if resp != nil {
			return nil, fmt.Errorf("GET %s: redirect refused", relPath)
		}
		return nil, transferError("GET", relPath, err)
	}
	code := resp.StatusCode
	if code == http.StatusOK || (offset > 0 && code == http.StatusPartialContent) {
		return resp, nil
	}
	resp.Body.Close()
	err = fmt.Errorf("GET %s: HTTP %d", relPath, code)
	if code == http.StatusTooManyRequests || code >= 500 && code < 600 {
		err = transient{err}
	}
	return nil, err
}
