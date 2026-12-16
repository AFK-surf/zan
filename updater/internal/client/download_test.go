package client

import (
	"context"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"os"
	"strings"
	"sync/atomic"
	"syscall"
	"testing"
	"testing/iotest"
	"testing/synctest"
	"time"
)

const artifactPath = "releases/1.0.0/test.zip"

func TestDownloadResume(t *testing.T) {
	const data = "abcdefghij"
	const tag = `"first"`
	const suffix = "bytes 3-9/10"
	for _, tc := range []struct {
		name, etag                  string
		code                        int
		contentRange, body, failure string
	}{
		{"resume", tag, 206, suffix, data[3:], ""},
		{"weak validator", `W/"weak"`, 206, suffix, data[3:], ""},
		{"no validator", "", 206, suffix, data[3:], ""},
		{"changed ETag", tag, 200, "", data, ""},
		{"invalid start", tag, 206, "bytes 2-9/10", data[3:], "invalid Content-Range"},
		{"invalid total", tag, 206, "bytes 3-9/11", data[3:], "invalid Content-Range"},
		{"invalid end", tag, 206, "bytes 3-8/10", data[3:], "invalid Content-Range"},
		{"missing range", tag, 206, "", data[3:], "invalid Content-Range"},
		{"range refused", tag, 416, "bytes */10", "", "HTTP 416"},
		{"overflow", tag, 206, suffix, data[3:] + "!", "size mismatch"},
		{"wrong digest", tag, 206, suffix, "XXXXXXX", "sha256 mismatch"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			t.Parallel()
			var calls atomic.Int32
			srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				if r.Header.Get("Accept-Encoding") != "identity" {
					t.Error("artifact offsets require identity encoding")
				}
				switch calls.Add(1) {
				case 1:
					if r.Header.Get("Range") != "" || r.Header.Get("If-Range") != "" {
						t.Error("unexpected initial range")
					}
					w.Header().Set("Content-Length", "10")
					w.Header().Set("ETag", tc.etag)
					if tc.code == 200 {
						io.WriteString(w, "OLD")
					} else {
						io.WriteString(w, data[:3])
					}
					// Close before the declared Content-Length, forcing unexpected EOF.
				case 2:
					if got := r.Header.Get("Range"); got != "bytes=3-" {
						t.Errorf("unexpected range %q", got)
					}
					wantTag := ""
					if tc.etag == tag {
						wantTag = tag
					}
					if got := r.Header.Get("If-Range"); got != wantTag {
						t.Errorf("If-Range %q, want %q", got, wantTag)
					}
					if tc.code == 200 {
						w.Header().Set("ETag", `"second"`)
					}
					if tc.contentRange != "" {
						w.Header().Set("Content-Range", tc.contentRange)
					}
					w.WriteHeader(tc.code)
					io.WriteString(w, tc.body)
				default:
					t.Error("unexpected extra request")
					w.WriteHeader(400)
				}
			}))
			defer srv.Close()
			path, err := downloadVerified(t.Context(), srv.Client(), srv.URL, artifactPath, fmt.Sprintf("%x", sha256.Sum256([]byte(data))), int64(len(data)), true, nil)
			if path != "" {
				defer os.Remove(path)
			}
			if calls.Load() != 2 {
				t.Fatalf("got %d requests", calls.Load())
			}
			if tc.failure != "" {
				if path != "" || err == nil || !strings.Contains(err.Error(), tc.failure) {
					t.Fatalf("path %q error %v, want %s", path, err, tc.failure)
				}
				return
			}
			if err != nil {
				t.Fatal(err)
			}
			if got, err := os.ReadFile(path); err != nil || string(got) != data {
				t.Fatalf("download %q: %v", got, err)
			}
		})
	}
}

func TestRestartProgress(t *testing.T) {
	// Simulate a 200 restart followed by a second interruption and 206.
	synctest.Test(t, func(t *testing.T) {
		const data = "abcdefghij"
		calls := 0
		c := &http.Client{Transport: roundTripFunc(func(r *http.Request) (*http.Response, error) {
			time.Sleep(progressInterval)
			calls++
			resp := &http.Response{Header: make(http.Header), StatusCode: 200}
			switch calls {
			case 1:
				resp.Header.Set("ETag", `"old"`)
				resp.Body = io.NopCloser(strings.NewReader("OUTDATED"))
			case 2:
				if r.Header.Get("Range") != "bytes=8-" || r.Header.Get("If-Range") != `"old"` {
					t.Fatal(r.Header)
				}
				resp.Header.Set("ETag", `"new"`)
				resp.Body = io.NopCloser(strings.NewReader(data[:3]))
			case 3:
				if r.Header.Get("Range") != "bytes=3-" || r.Header.Get("If-Range") != `"new"` {
					t.Fatal(r.Header)
				}
				resp.StatusCode = 206
				resp.Header.Set("Content-Range", "bytes 3-9/10")
				resp.Body = io.NopCloser(strings.NewReader(data[3:]))
			}
			return resp, nil
		})}
		var seen []int64
		path, err := downloadVerified(t.Context(), c, "https://feed.invalid", artifactPath, fmt.Sprintf("%x", sha256.Sum256([]byte(data))), 10, false, func(done int64) { seen = append(seen, done) })
		if err != nil {
			t.Fatal(err)
		}
		defer os.Remove(path)
		if len(seen) != 2 || seen[0] != 8 || seen[1] != 10 {
			t.Fatalf("progress %v", seen)
		}
	})
}

func TestEnvelopeRetries(t *testing.T) {
	t.Parallel()
	var calls atomic.Int32
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("Cache-Control") != "no-cache" || r.Header.Get("Range") != "" {
			t.Error("incorrect manifest headers")
		}
		switch calls.Add(1) {
		case 1:
			w.WriteHeader(429)
		case 2:
			w.Header().Set("Content-Length", "20")
			io.WriteString(w, "truncated")
		case 3:
			io.WriteString(w, "envelope")
		}
	}))
	defer srv.Close()
	body, base, err := fetchLatestEnvelope(t.Context(), srv.Client(), []string{srv.URL}, true)
	if err != nil || string(body) != "envelope" || base != srv.URL || calls.Load() != 3 {
		t.Fatalf("got %q from %q after %d calls: %v", body, base, calls.Load(), err)
	}
}

func TestRetryLimitAndCancellation(t *testing.T) {
	for _, tc := range []struct {
		code, want int
		cancel     bool
	}{
		{503, 3, false}, {404, 1, false}, {429, 1, true},
	} {
		synctest.Test(t, func(t *testing.T) {
			ctx, cancel := context.WithCancel(t.Context())
			defer cancel()
			calls := 0
			c := &http.Client{Transport: roundTripFunc(func(*http.Request) (*http.Response, error) {
				calls++
				return &http.Response{StatusCode: tc.code, Body: http.NoBody}, nil
			})}
			if tc.cancel {
				time.AfterFunc(time.Millisecond, cancel)
			}
			start := time.Now()
			_, err := downloadVerified(ctx, c, "https://feed.invalid", artifactPath, "", 10, false, nil)
			if err == nil || calls != tc.want {
				t.Fatalf("HTTP %d: %d calls, error %v", tc.code, calls, err)
			}
			if tc.cancel && (!errors.Is(err, context.Canceled) || time.Since(start) != time.Millisecond) {
				t.Fatalf("failed to stop during backoff: %v after %s", err, time.Since(start))
			}
		})
	}
}

func TestTransportErrorsKeepMirrorPrivate(t *testing.T) {
	const mirror = "https://user:pass@private.invalid"
	for _, tc := range []struct {
		err  error
		want string
	}{
		{&net.DNSError{Name: "private.invalid", Err: mirror}, "DNS lookup failed"},
		{&tls.CertificateVerificationError{Err: errors.New(mirror)}, "TLS handshake failed"},
		{x509.HostnameError{Host: "private.invalid"}, "TLS handshake failed"},
		{context.DeadlineExceeded, "timed out"},
		{syscall.ECONNREFUSED, "connection refused"},
		{syscall.ECONNRESET, "connection reset"},
		{io.ErrUnexpectedEOF, "unexpected EOF"},
		{&net.OpError{Op: "proxyconnect", Err: syscall.ECONNREFUSED}, "proxy connection failed"},
		{errors.New(mirror), "request failed"},
	} {
		synctest.Test(t, func(t *testing.T) {
			c := &http.Client{Transport: roundTripFunc(func(*http.Request) (*http.Response, error) {
				return nil, &url.Error{Op: "GET", URL: mirror, Err: tc.err}
			})}
			_, _, err := fetchLatestEnvelope(t.Context(), c, []string{mirror}, false)
			if err == nil || err.Error() != "GET latest.json: "+tc.want {
				t.Errorf("got %v, want sanitized %q", err, tc.want)
			}
		})
	}
}

func TestRedirectRefusalIsPrivateAndTerminal(t *testing.T) {
	for _, target := range []string{"https://other.invalid/latest.json", "http://feed.invalid/latest.json"} {
		c := newSafeHTTPClient(false)
		calls := 0
		c.Transport = roundTripFunc(func(*http.Request) (*http.Response, error) {
			calls++
			return &http.Response{StatusCode: http.StatusFound, Header: http.Header{"Location": {target}}, Body: http.NoBody}, nil
		})
		_, _, err := fetchLatestEnvelope(t.Context(), c, []string{"https://user:pass@feed.invalid"}, false)
		if calls != 1 || err == nil || err.Error() != "GET latest.json: redirect refused" {
			t.Fatalf("redirect: %v after %d calls", err, calls)
		}
	}
}

func TestBodyFailureIsPrivateAndSharesRetryBudget(t *testing.T) {
	synctest.Test(t, func(t *testing.T) {
		const mirror = "https://user:pass@private.invalid"
		calls := 0
		c := &http.Client{Transport: roundTripFunc(func(r *http.Request) (*http.Response, error) {
			calls++
			switch calls {
			case 1:
				return nil, syscall.ECONNRESET
			case 2:
				return &http.Response{StatusCode: 503, Body: http.NoBody}, nil
			}
			body := io.NopCloser(iotest.ErrReader(fmt.Errorf("%s: %w", mirror, syscall.ECONNRESET)))
			return &http.Response{StatusCode: 200, Body: body}, nil
		})}
		path, err := downloadVerified(t.Context(), c, mirror, artifactPath, "", 10, false, nil)
		if calls != 3 || path != "" || err == nil || err.Error() != "transfer "+artifactPath+": connection reset" {
			t.Fatalf("got %q, %v after %d calls", path, err, calls)
		}
	})
}
