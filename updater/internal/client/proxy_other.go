//go:build !darwin && !windows

package client

import "context"

func systemProxy(context.Context) proxySettings { return proxySettings{} }
