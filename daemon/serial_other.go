//go:build !linux

package main

import (
	"fmt"
	"os"
)

func openSerial(dev string, baud int) (*os.File, error) {
	return nil, fmt.Errorf("serial ioctl (%s @ %d) only supported on Linux; use -stdout on host", dev, baud)
}
