//go:build linux

package main

import (
	"fmt"
	"os"
	"syscall"
	"unsafe"
)

const (
	ioctlTCGETS = 0x5401
	ioctlTCSETS = 0x5402
	cbaudMask   = 0x100f // Linux asm-generic/termbits.h CBAUD (includes CBAUDEX)
)

func baudFlag(baud int) (uint32, error) {
	switch baud {
	case 9600:
		return syscall.B9600, nil
	case 19200:
		return syscall.B19200, nil
	case 38400:
		return syscall.B38400, nil
	case 57600:
		return syscall.B57600, nil
	case 115200:
		return syscall.B115200, nil
	case 230400:
		return syscall.B230400, nil
	case 460800:
		return syscall.B460800, nil
	case 921600:
		return syscall.B921600, nil
	default:
		return 0, fmt.Errorf("unsupported baud rate %d (use 115200, 230400, 460800, or 921600)", baud)
	}
}

func openSerial(dev string, baud int) (*os.File, error) {
	bf, err := baudFlag(baud)
	if err != nil {
		return nil, err
	}
	f, err := os.OpenFile(dev, os.O_WRONLY|syscall.O_NOCTTY|syscall.O_NONBLOCK, 0)
	if err != nil {
		return nil, err
	}
	// Clear O_NONBLOCK for normal blocking writes now that the port is open.
	if err := syscall.SetNonblock(int(f.Fd()), false); err != nil {
		f.Close()
		return nil, fmt.Errorf("clear nonblock on %s: %w", dev, err)
	}

	var t syscall.Termios
	if _, _, errno := syscall.Syscall(syscall.SYS_IOCTL, f.Fd(), ioctlTCGETS, uintptr(unsafe.Pointer(&t))); errno != 0 {
		f.Close()
		return nil, fmt.Errorf("TCGETS %s: %w", dev, errno)
	}

	// Raw 8N1 output: disable ONLCR/OPOST and canonical processing so framing is exact.
	t.Iflag &^= syscall.IGNBRK | syscall.BRKINT | syscall.PARMRK | syscall.ISTRIP |
		syscall.INLCR | syscall.IGNCR | syscall.ICRNL | syscall.IXON | syscall.IXOFF
	t.Oflag &^= syscall.OPOST
	t.Lflag &^= syscall.ECHO | syscall.ECHONL | syscall.ICANON | syscall.ISIG | syscall.IEXTEN
	t.Cflag &^= syscall.CSIZE | syscall.PARENB | syscall.CSTOPB | cbaudMask
	t.Cflag |= syscall.CS8 | syscall.CLOCAL | bf
	t.Ispeed = bf
	t.Ospeed = bf

	if _, _, errno := syscall.Syscall(syscall.SYS_IOCTL, f.Fd(), ioctlTCSETS, uintptr(unsafe.Pointer(&t))); errno != 0 {
		f.Close()
		return nil, fmt.Errorf("TCSETS %s: %w", dev, errno)
	}
	return f, nil
}
