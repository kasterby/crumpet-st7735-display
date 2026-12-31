package main

import (
	"bufio"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"net"
	"os"
	"os/signal"
	"strconv"
	"strings"
	"syscall"
	"time"
)

// Frame holds the compact telemetry snapshot sent to the ESP8266 ST7735 display.
type Frame struct {
	TimeStr string // HH:MM:SS
	DateStr string // Tue 22 Dec
	State   string // READY, LISTEN, THINK, SPEAK, MUTED, OFFLINE
	Muted   int    // 0 or 1
	Volume  int    // 0..100
	IP      string // IPv4 or "--"
	RSSI    int    // dBm (negative) or 0 if unavailable
	RAMPct  int    // 0..100 used RAM %
	CPUPct  int    // 0..100 CPU %
	Slot    string // A, B, or ?
	Wake    string // wake word id or "--"
}

// crc16CCITT computes CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF).
// Must match the identical helper in esp8266_st7735.ino.
func crc16CCITT(data []byte) uint16 {
	var crc uint16 = 0xFFFF
	for _, b := range data {
		crc ^= uint16(b) << 8
		for i := 0; i < 8; i++ {
			if (crc & 0x8000) != 0 {
				crc = (crc << 1) ^ 0x1021
			} else {
				crc <<= 1
			}
		}
	}
	return crc
}

func sanitizeField(s string, maxLen int) string {
	s = strings.TrimSpace(s)
	s = strings.ReplaceAll(s, "|", "/")
	s = strings.ReplaceAll(s, "\r", "")
	s = strings.ReplaceAll(s, "\n", "")
	if len(s) > maxLen {
		s = s[:maxLen]
	}
	if s == "" {
		return "--"
	}
	return s
}

// Encode formats a frame as "@T5D|<fields>|<CRC16>\n".
func (f Frame) Encode() string {
	payload := fmt.Sprintf("%s|%s|%s|%d|%d|%s|%d|%d|%d|%s|%s",
		sanitizeField(f.TimeStr, 8),
		sanitizeField(f.DateStr, 12),
		sanitizeField(f.State, 8),
		f.Muted,
		clamp(f.Volume, 0, 100),
		sanitizeField(f.IP, 15),
		f.RSSI,
		clamp(f.RAMPct, 0, 100),
		clamp(f.CPUPct, 0, 100),
		sanitizeField(f.Slot, 4),
		sanitizeField(f.Wake, 14),
	)
	crc := crc16CCITT([]byte(payload))
	return fmt.Sprintf("@T5D|%s|%04X\n", payload, crc)
}

func clamp(v, lo, hi int) int {
	if v < lo {
		return lo
	}
	if v > hi {
		return hi
	}
	return v
}

type stateJSON struct {
	Speaker struct {
		Volume int `json:"volume"`
	} `json:"speaker"`
	Microphone struct {
		Muted bool `json:"muted"`
	} `json:"microphone"`
	Wake struct {
		Words []struct {
			ID string `json:"id"`
		} `json:"words"`
	} `json:"wake"`
}

func readStateJSON(path string) (vol int, muted bool, wake string) {
	b, err := os.ReadFile(path)
	if err != nil {
		return 0, false, "--"
	}
	var st stateJSON
	if err := json.Unmarshal(b, &st); err != nil {
		return 0, false, "--"
	}
	w := "--"
	if len(st.Wake.Words) > 0 && st.Wake.Words[0].ID != "" {
		w = st.Wake.Words[0].ID
	}
	return st.Speaker.Volume, st.Microphone.Muted, w
}

func readGPIOPrivacyMuted(path string) (bool, bool) {
	b, err := os.ReadFile(path)
	if err != nil {
		return false, false
	}
	s := strings.TrimSpace(string(b))
	return s == "1", true
}

func readSlot(path string) string {
	b, err := os.ReadFile(path)
	if err != nil {
		return "?"
	}
	s := strings.ToUpper(strings.TrimSpace(string(b)))
	if s == "" {
		return "?"
	}
	return s
}

func readIPv4(ifname string) string {
	iface, err := net.InterfaceByName(ifname)
	if err != nil {
		return "--"
	}
	addrs, err := iface.Addrs()
	if err != nil {
		return "--"
	}
	for _, a := range addrs {
		ipNet, ok := a.(*net.IPNet)
		if !ok || ipNet.IP == nil {
			continue
		}
		v4 := ipNet.IP.To4()
		if v4 != nil && !v4.IsLoopback() {
			return v4.String()
		}
	}
	return "--"
}

func parseWirelessRSSI(content, ifname string) int {
	sc := bufio.NewScanner(strings.NewReader(content))
	prefix := ifname + ":"
	for sc.Scan() {
		line := strings.TrimSpace(sc.Text())
		if !strings.HasPrefix(line, prefix) {
			continue
		}
		fields := strings.Fields(strings.TrimPrefix(line, prefix))
		// fields: status link level noise ...
		if len(fields) >= 3 {
			lvl := strings.TrimSuffix(fields[2], ".")
			if v, err := strconv.Atoi(lvl); err == nil {
				if v > 0 {
					v = v - 256
				}
				return v
			}
		}
	}
	return 0
}

func readWirelessRSSI(path, ifname string) int {
	b, err := os.ReadFile(path)
	if err != nil {
		return 0
	}
	return parseWirelessRSSI(string(b), ifname)
}

func parseMemUsedPct(content string) int {
	var total, avail, free, buffers, cached int64
	sc := bufio.NewScanner(strings.NewReader(content))
	for sc.Scan() {
		fields := strings.Fields(sc.Text())
		if len(fields) < 2 {
			continue
		}
		v, err := strconv.ParseInt(fields[1], 10, 64)
		if err != nil {
			continue
		}
		switch fields[0] {
		case "MemTotal:":
			total = v
		case "MemAvailable:":
			avail = v
		case "MemFree:":
			free = v
		case "Buffers:":
			buffers = v
		case "Cached:":
			cached = v
		}
	}
	if total <= 0 {
		return 0
	}
	if avail == 0 {
		avail = free + buffers + cached
	}
	used := total - avail
	if used < 0 {
		used = 0
	}
	return int((used * 100) / total)
}

type cpuSample struct {
	idle  uint64
	total uint64
	valid bool
}

func readCPUSample(path string) cpuSample {
	f, err := os.Open(path)
	if err != nil {
		return cpuSample{}
	}
	defer f.Close()
	sc := bufio.NewScanner(f)
	if !sc.Scan() {
		return cpuSample{}
	}
	fields := strings.Fields(sc.Text())
	if len(fields) < 5 || fields[0] != "cpu" {
		return cpuSample{}
	}
	var vals []uint64
	for _, s := range fields[1:] {
		v, err := strconv.ParseUint(s, 10, 64)
		if err != nil {
			return cpuSample{}
		}
		vals = append(vals, v)
	}
	var total uint64
	for _, v := range vals {
		total += v
	}
	idle := vals[3]
	if len(vals) > 4 {
		idle += vals[4] // iowait
	}
	return cpuSample{idle: idle, total: total, valid: true}
}

func cpuUsagePct(prev, curr cpuSample) int {
	if !prev.valid || !curr.valid || curr.total <= prev.total {
		return 0
	}
	dt := curr.total - prev.total
	di := curr.idle - prev.idle
	if di >= dt {
		return 0
	}
	return int(((dt - di) * 100) / dt)
}

type logTracker struct {
	path        string
	offset      int64
	voiceState  string
	voiceExpiry time.Time
}

func (t *logTracker) poll(now time.Time) string {
	fi, err := os.Stat(t.path)
	if err == nil {
		if fi.Size() < t.offset {
			t.offset = 0
		}
		if t.offset == 0 && fi.Size() > 8192 {
			t.offset = fi.Size() - 8192
		}
		if fi.Size() > t.offset {
			if f, err := os.Open(t.path); err == nil {
				if _, err := f.Seek(t.offset, io.SeekStart); err == nil {
					buf, _ := io.ReadAll(io.LimitReader(f, 32768))
					t.offset += int64(len(buf))
					t.ingest(string(buf), now)
				}
				f.Close()
			}
		}
	}
	if t.voiceState != "" && now.After(t.voiceExpiry) {
		t.voiceState = ""
	}
	return t.voiceState
}

func (t *logTracker) ingest(chunk string, now time.Time) {
	sc := bufio.NewScanner(strings.NewReader(chunk))
	for sc.Scan() {
		line := strings.ToLower(sc.Text())
		switch {
		case strings.Contains(line, "wake detected") || strings.Contains(line, "vendor wake: word accepted"):
			t.voiceState = "LISTEN"
			t.voiceExpiry = now.Add(15 * time.Second)
		case strings.Contains(line, "realtime: heard") || strings.Contains(line, "stt-end") || strings.Contains(line, "intent-start"):
			t.voiceState = "THINK"
			t.voiceExpiry = now.Add(20 * time.Second)
		case strings.Contains(line, "realtime: replying") || strings.Contains(line, "tts-start") || strings.Contains(line, "replying"):
			t.voiceState = "SPEAK"
			t.voiceExpiry = now.Add(30 * time.Second)
		case strings.Contains(line, "wake words listening again") || strings.Contains(line, "session closed") ||
			strings.Contains(line, "run-end") || strings.Contains(line, "cancel request"):
			t.voiceState = ""
		}
	}
}

func collectFrame(now time.Time, prevCPU cpuSample, lt *logTracker, iface string) (Frame, cpuSample) {
	currCPU := readCPUSample("/proc/stat")
	cpuPct := cpuUsagePct(prevCPU, currCPU)

	memBytes, _ := os.ReadFile("/proc/meminfo")
	ramPct := parseMemUsedPct(string(memBytes))

	vol, stMuted, wake := readStateJSON("/data/misc/echolocal/state.json")
	hwMuted, hwOK := readGPIOPrivacyMuted("/sys/devices/platform/gpio-privacy/state")
	muted := stMuted
	if hwOK {
		muted = hwMuted
	}
	mutedInt := 0
	if muted {
		mutedInt = 1
	}

	ip := readIPv4(iface)
	rssi := readWirelessRSSI("/proc/net/wireless", iface)
	slot := readSlot("/run/techo5/slot")

	voice := lt.poll(now)
	state := "READY"
	switch {
	case muted:
		state = "MUTED"
	case voice != "":
		state = voice
	case ip == "--":
		state = "OFFLINE"
	}

	return Frame{
		TimeStr: now.Format("15:04:05"),
		DateStr: now.Format("Mon 02 Jan"),
		State:   state,
		Muted:   mutedInt,
		Volume:  vol,
		IP:      ip,
		RSSI:    rssi,
		RAMPct:  ramPct,
		CPUPct:  cpuPct,
		Slot:    slot,
		Wake:    wake,
	}, currCPU
}

func main() {
	dev := flag.String("dev", "/dev/ttyMT0", "UART device")
	baud := flag.Int("baud", 115200, "UART baud rate")
	iface := flag.String("iface", "wlan0", "Wi-Fi interface name")
	interval := flag.Duration("interval", 500*time.Millisecond, "poll interval")
	toStdout := flag.Bool("stdout", false, "write frames to stdout instead of opening serial device")
	once := flag.Bool("once", false, "emit one frame and exit")
	flag.Parse()

	var out io.Writer
	var serialFile *os.File
	if *toStdout {
		out = os.Stdout
	} else {
		f, err := openSerial(*dev, *baud)
		if err != nil {
			fmt.Fprintf(os.Stderr, "crumpet-displayd: open %s @ %d: %v\n", *dev, *baud, err)
			os.Exit(1)
		}
		serialFile = f
		defer serialFile.Close()
		out = serialFile
	}

	lt := &logTracker{path: "/data/techo5-linux/echod.log"}
	prevCPU := readCPUSample("/proc/stat")

	if *once {
		time.Sleep(150 * time.Millisecond)
		fr, _ := collectFrame(time.Now(), prevCPU, lt, *iface)
		_, _ = io.WriteString(out, fr.Encode())
		return
	}

	sigCh := make(chan os.Signal, 1)
	signal.Notify(sigCh, syscall.SIGINT, syscall.SIGTERM)

	ticker := time.NewTicker(*interval)
	defer ticker.Stop()

	var lastLine string
	var lastSent time.Time

	for {
		select {
		case <-sigCh:
			return
		case now := <-ticker.C:
			var fr Frame
			fr, prevCPU = collectFrame(now, prevCPU, lt, *iface)
			line := fr.Encode()
			// Always send when anything changes, or at least once every 2 seconds as heartbeat.
			if line != lastLine || now.Sub(lastSent) >= 2*time.Second {
				if _, err := io.WriteString(out, line); err != nil {
					fmt.Fprintf(os.Stderr, "crumpet-displayd: write error: %v\n", err)
				}
				lastLine = line
				lastSent = now
			}
		}
	}
}
