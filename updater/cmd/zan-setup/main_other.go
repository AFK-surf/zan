//go:build !windows

package main

import (
	"fmt"
	"os"
)

func main() {
	fmt.Fprintln(os.Stderr, "zan-setup is a Windows-only installer stub (build with GOOS=windows GOARCH=amd64).")
	os.Exit(1)
}
