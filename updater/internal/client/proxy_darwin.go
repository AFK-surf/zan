package client

import (
	"context"
	"os/exec"
	"time"
)

func systemProxy(ctx context.Context) proxySettings {
	ctx, cancel := context.WithTimeout(ctx, 2*time.Second)
	defer cancel()
	out, err := exec.CommandContext(ctx, "/usr/sbin/scutil", "--proxy").Output()
	if err != nil {
		return proxySettings{}
	}
	return parseScutilProxy(string(out))
}
