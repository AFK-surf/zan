//go:build !windows

package main

import (
	"fmt"
	"os"
)

func main() {
	fmt.Fprintln(os.Stderr, "zan-launcher is a Windows-only binary (build with GOOS=windows GOARCH=amd64).")
	os.Exit(1)
}
