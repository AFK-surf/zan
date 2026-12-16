package client

import (
	"context"
	"net"
	"net/http"
	"net/netip"
	"net/url"
	"path"
	"strconv"
	"strings"
	"sync"
)

type proxySettings struct {
	http, https, socks *url.URL
	exceptions         []string
}

// Cache the OS snapshot for one update check, including redirects and retries.
func proxyForCheck(load func(context.Context) proxySettings) func(*http.Request) (*url.URL, error) {
	var once sync.Once
	var settings proxySettings
	return func(req *http.Request) (*url.URL, error) {
		if proxy, err := http.ProxyFromEnvironment(req); proxy != nil || err != nil {
			return proxy, err
		}
		host := req.URL.Hostname()
		if strings.EqualFold(host, "localhost") || net.ParseIP(host).IsLoopback() {
			return nil, nil
		}
		once.Do(func() { settings = load(req.Context()) })
		return settings.forURL(req.URL), nil
	}
}

func (s proxySettings) forURL(u *url.URL) *url.URL {
	host := strings.TrimSuffix(strings.ToLower(u.Hostname()), ".")
	ip, _ := netip.ParseAddr(host)
	for _, raw := range s.exceptions {
		rule := strings.ToLower(strings.TrimSpace(raw))
		switch {
		case rule == "<local>":
			if !ip.IsValid() && !strings.Contains(host, ".") {
				return nil
			}
		case strings.HasPrefix(rule, "."):
			if host == rule[1:] || strings.HasSuffix(host, rule) {
				return nil
			}
		case strings.Contains(rule, "/"):
			if prefix, err := netip.ParsePrefix(rule); err == nil && prefix.Contains(ip) {
				return nil
			}
		default:
			if addr, err := netip.ParseAddr(rule); err == nil && addr == ip {
				return nil
			}
			if matched, _ := path.Match(rule, host); matched {
				return nil
			}
		}
	}
	if u.Scheme == "https" && s.https != nil {
		return s.https
	}
	if u.Scheme == "http" && s.http != nil {
		return s.http
	}
	return s.socks
}

// An HTTPS destination normally uses CONNECT via a plain HTTP proxy.
func proxyEndpoint(raw, scheme string) *url.URL {
	raw = strings.TrimSpace(raw)
	if !strings.Contains(raw, "://") {
		raw = scheme + "://" + raw
	}
	u, err := url.Parse(raw)
	if err != nil || u.Hostname() == "" || u.User != nil || u.Path != "" || u.RawQuery != "" || u.Fragment != "" {
		return nil
	}
	if _, _, err := net.SplitHostPort(u.Host); err != nil || strings.ContainsAny(u.Hostname(), ";=,*") {
		return nil
	}
	if strings.Contains(u.Hostname(), ":") {
		if _, err := netip.ParseAddr(u.Hostname()); err != nil {
			return nil
		}
	}
	if u.Scheme != "http" && u.Scheme != "https" && u.Scheme != "socks5" {
		return nil
	}
	if port, err := strconv.ParseUint(u.Port(), 10, 16); err != nil || port == 0 {
		return nil
	}
	return u
}

// Only read the global dictionary, never proxies scoped to a particular interface.
func parseScutilProxy(raw string) proxySettings {
	values := make(map[string]string)
	var settings proxySettings
	depth := 0
	inExceptions := false
	for line := range strings.Lines(raw) {
		line = strings.TrimSpace(line)
		key, value, _ := strings.Cut(line, " : ")
		switch {
		case strings.HasSuffix(line, "{"):
			inExceptions = depth == 1 && key == "ExceptionsList"
			depth++
		case line == "}":
			depth--
		case depth == 1:
			values[key] = value
		case depth == 2 && inExceptions:
			settings.exceptions = append(settings.exceptions, value)
		}
	}
	if depth != 0 {
		return proxySettings{}
	}
	endpoint := func(name, scheme string) *url.URL {
		if values[name+"Enable"] != "1" {
			return nil
		}
		return proxyEndpoint(net.JoinHostPort(values[name+"Proxy"], values[name+"Port"]), scheme)
	}
	settings.http = endpoint("HTTP", "http")
	settings.https = endpoint("HTTPS", "http")
	if settings.https == nil {
		settings.https = settings.http
	}
	settings.socks = endpoint("SOCKS", "socks5")
	if values["ExcludeSimpleHostnames"] == "1" {
		settings.exceptions = append(settings.exceptions, "<local>")
	}
	return settings
}

func parseWindowsProxy(enabled bool, server, override string) proxySettings {
	if !enabled {
		return proxySettings{}
	}
	s := proxySettings{exceptions: strings.Split(override, ";")}
	if !strings.Contains(server, "=") {
		s.http = proxyEndpoint(server, "http")
		s.https = s.http
		return s
	}
	for part := range strings.SplitSeq(server, ";") {
		key, addr, _ := strings.Cut(part, "=")
		switch strings.ToLower(strings.TrimSpace(key)) {
		case "http":
			s.http = proxyEndpoint(addr, "http")
		case "https":
			s.https = proxyEndpoint(addr, "http")
		case "socks":
			s.socks = proxyEndpoint(addr, "socks5")
		}
	}
	return s
}
