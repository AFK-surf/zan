package client

import (
	"context"
	"io"
	"net/http"
	"net/http/httptest"
	"net/url"
	"os"
	"os/exec"
	"strings"
	"sync/atomic"
	"testing"
)

func checkProxy(t *testing.T, settings proxySettings, raw, want string) {
	t.Helper()
	u, err := url.Parse(raw)
	if err != nil {
		t.Fatal(err)
	}
	got := ""
	if p := settings.forURL(u); p != nil {
		got = p.String()
	}
	if got != want {
		t.Errorf("%s: got %q, want %q", raw, got, want)
	}
}

func TestScutilProxy(t *testing.T) {
	const sample = `<dictionary> {
  ExceptionsList : <array> {
    0 : exact.example
    1 : *.home
    2 : .internal
    3 : 192.0.2.3
    4 : 10.0.0.0/8
    5 : <local>
    6 : 2001:db8::/32
  }
  HTTPEnable : 1
  HTTPProxy : 127.0.0.1
  HTTPPort : 8888
  HTTPSEnable : 1
  HTTPSProxy : ::1
  HTTPSPort : 9999
  SOCKSEnable : 1
  SOCKSProxy : localhost
  SOCKSPort : 1080
  __SCOPED__ : <dictionary> {
    en0 : <dictionary> {
      HTTPSProxy : scoped.invalid
    }
  }
}`
	s := parseScutilProxy(sample)
	for _, host := range []string{"ExACt.example.", "x.home", "sub.internal", "internal", "192.0.2.3", "10.1.2.3", "printer", "[2001:db8::1]"} {
		checkProxy(t, s, "https://"+host, "")
	}
	for _, host := range []string{"other.example", "sub.exact.example", "notinternal.example", "192.0.2.30", "11.1.2.3"} {
		checkProxy(t, s, "https://"+host, "http://[::1]:9999")
	}
	checkProxy(t, s, "http://other.example", "http://127.0.0.1:8888")
	httpOnly := strings.Replace(sample, "HTTPSEnable : 1", "HTTPSEnable : 0", 1)
	checkProxy(t, parseScutilProxy(httpOnly), "https://other.example", "http://127.0.0.1:8888")
	socksOnly := strings.Replace(httpOnly, "HTTPEnable : 1", "HTTPEnable : 0", 1)
	checkProxy(t, parseScutilProxy(socksOnly), "https://other.example", "socks5://localhost:1080")
	checkProxy(t, parseScutilProxy(sample[:len(sample)-1]), "https://other.example", "")
	checkProxy(t, parseScutilProxy(strings.Replace(socksOnly, "1080", "65536", 1)), "https://other.example", "")
}

func TestWindowsProxy(t *testing.T) {
	const target = "https://updates.example"
	checkProxy(t, parseWindowsProxy(false, "host:80", ""), target, "")
	checkProxy(t, parseWindowsProxy(true, "host:80", "*"), target, "")
	checkProxy(t, parseWindowsProxy(true, "host:80", ""), target, "http://host:80")
	checkProxy(t, parseWindowsProxy(true, "http=web:80;socks=s:1080", ""), target, "socks5://s:1080")
	s := parseWindowsProxy(true, "http=web:80; HTTPS = secure:443; socks=s:1080", "<local>;*.internal; 192.168.*;dev-*.example")
	checkProxy(t, s, target, "http://secure:443")
	checkProxy(t, s, "http://updates.example", "http://web:80")
	for _, host := range []string{"printer", "a.b.internal", "192.168.0.1", "dev-1.example"} {
		checkProxy(t, s, "https://"+host, "")
	}
	for _, bad := range []string{"", ":8080", "invalid:port", "host:-1", "host:0", "host:100000", "bad host:8080", "proxy:80/path", "user:password@proxy:80", "ftp://host:80"} {
		checkProxy(t, parseWindowsProxy(true, bad, ""), target, "")
	}
}

func TestProxyForCheck(t *testing.T) {
	// ProxyFromEnvironment caches process-wide. Exercise both precedence and
	// fallback in a fresh process without observing the developer's proxies.
	if os.Getenv("ZAN_PROXY_TEST_CHILD") == "" {
		cmd := exec.Command(os.Args[0], "-test.run=^TestProxyForCheck$")
		cmd.Env = append(os.Environ(), "ZAN_PROXY_TEST_CHILD=1", "HTTP_PROXY=", "http_proxy=", "https_proxy=", "HTTPS_PROXY=http://env.invalid:1234", "NO_PROXY=", "no_proxy=")
		if out, err := cmd.CombinedOutput(); err != nil {
			t.Fatalf("%v: %s", err, out)
		}
		return
	}

	const body = "signed feed"
	origin := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		io.WriteString(w, body)
	}))
	defer origin.Close()
	var forwarded atomic.Int32
	proxy := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if !r.URL.IsAbs() || r.URL.Host != "feed.invalid" || r.URL.Path != "/latest.json" {
			t.Errorf("wrong proxy request %v", r.URL)
		}
		resp, err := origin.Client().Get(origin.URL + r.URL.Path)
		if err != nil {
			t.Error(err)
			w.WriteHeader(502)
			return
		}
		defer resp.Body.Close()
		forwarded.Add(1)
		io.Copy(w, resp.Body)
	}))
	defer proxy.Close()

	c := newSafeHTTPClient(true)
	defer c.CloseIdleConnections()
	tr := c.Transport.(*http.Transport)
	var loads atomic.Int32
	tr.Proxy = proxyForCheck(func(context.Context) proxySettings {
		loads.Add(1)
		return parseWindowsProxy(true, proxy.Listener.Addr().String(), "")
	})
	req, _ := http.NewRequest(http.MethodGet, "https://feed.invalid", nil)
	if p, err := tr.Proxy(req); err != nil || p == nil || p.Host != "env.invalid:1234" || loads.Load() != 0 {
		t.Fatal("environment must take precedence")
	}
	for range 2 {
		got, _, err := fetchLatestEnvelope(t.Context(), c, []string{"http://feed.invalid"}, true)
		if err != nil || string(got) != body {
			t.Fatalf("feed %q: %v", got, err)
		}
	}
	if loads.Load() != 1 || forwarded.Load() != 2 {
		t.Fatalf("OS loads %d, requests forwarded %d", loads.Load(), forwarded.Load())
	}
}

func TestProxyConnectErrorIsPrivate(t *testing.T) {
	proxy := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodConnect {
			t.Error("expected CONNECT")
		}
		w.WriteHeader(http.StatusProxyAuthRequired)
	}))
	defer proxy.Close()
	u, _ := url.Parse(proxy.URL)
	c := newSafeHTTPClient(false)
	defer c.CloseIdleConnections()
	c.Transport.(*http.Transport).Proxy = http.ProxyURL(u)
	_, _, err := fetchLatestEnvelope(t.Context(), c, []string{"https://user:secret@feed.invalid"}, false)
	if err == nil || err.Error() != "GET latest.json: proxy connection failed" {
		t.Fatalf("unexpected error %v", err)
	}
}
