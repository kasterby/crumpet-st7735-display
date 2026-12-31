package main

import (
	"strings"
	"testing"
	"time"
)

func TestCRC16CCITT(t *testing.T) {
	// Standard check vector for CRC-16/CCITT-FALSE ("123456789" -> 0x29B1)
	if got := crc16CCITT([]byte("123456789")); got != 0x29B1 {
		t.Fatalf("crc16CCITT(123456789) = 0x%04X, want 0x29B1", got)
	}
}

func TestFrameEncode(t *testing.T) {
	f := Frame{
		TimeStr: "20:15:04",
		DateStr: "Tue 22 Dec",
		State:   "READY",
		Muted:   0,
		Volume:  15,
		IP:      "192.168.1.42",
		RSSI:    -52,
		RAMPct:  16,
		CPUPct:  11,
		Slot:    "A",
		Wake:    "alexa",
	}
	got := f.Encode()
	if !strings.HasPrefix(got, "@T5D|20:15:04|Tue 22 Dec|READY|0|15|192.168.1.42|-52|16|11|A|alexa|") {
		t.Fatalf("unexpected encoded frame: %q", got)
	}
	if !strings.HasSuffix(got, "\n") {
		t.Fatalf("missing newline: %q", got)
	}
	trimmed := strings.TrimSuffix(strings.TrimPrefix(got, "@T5D|"), "\n")
	idx := strings.LastIndex(trimmed, "|")
	payload := trimmed[:idx]
	hexCRC := trimmed[idx+1:]
	want := crc16CCITT([]byte(payload))
	if hexCRC != strings.ToUpper(hexCRC) || len(hexCRC) != 4 {
		t.Fatalf("bad crc field %q", hexCRC)
	}
	if gotHex := got[len(got)-5 : len(got)-1]; gotHex != formatHex4(want) {
		t.Fatalf("crc mismatch: got %s want %04X", gotHex, want)
	}
}

func formatHex4(v uint16) string {
	const digits = "0123456789ABCDEF"
	return string([]byte{
		digits[(v>>12)&0xF],
		digits[(v>>8)&0xF],
		digits[(v>>4)&0xF],
		digits[v&0xF],
	})
}

func TestParseMemUsedPct(t *testing.T) {
	sample := "MemTotal:         237548 kB\nMemFree:          140000 kB\nMemAvailable:     192512 kB\n"
	got := parseMemUsedPct(sample)
	if got != 18 {
		t.Fatalf("parseMemUsedPct = %d, want 18", got)
	}
}

func TestParseWirelessRSSI(t *testing.T) {
	sample := "Inter-| sta-|   Quality        |   Discarded packets\n face | tus | link level noise\n wlan0: 0000   58.  -52.  -95.        0\n"
	if got := parseWirelessRSSI(sample, "wlan0"); got != -52 {
		t.Fatalf("parseWirelessRSSI = %d, want -52", got)
	}
}

func TestLogTrackerStates(t *testing.T) {
	now := time.Unix(1000, 0)
	lt := &logTracker{}
	lt.ingest("I [ 10.00] wake detected slot=1 id=alexa\n", now)
	if lt.voiceState != "LISTEN" {
		t.Fatalf("want LISTEN, got %q", lt.voiceState)
	}
	lt.ingest("I [ 12.00] realtime: replying text=hello\n", now)
	if lt.voiceState != "SPEAK" {
		t.Fatalf("want SPEAK, got %q", lt.voiceState)
	}
	lt.ingest("I [ 15.00] wake words listening again active=[alexa]\n", now)
	if lt.voiceState != "" {
		t.Fatalf("want cleared state, got %q", lt.voiceState)
	}
}
