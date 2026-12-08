// SPDX-License-Identifier: GPL-2.0-only

// Command luxairvideo is the Classic AirPlay video receiver ("LuxMIPS Video"). It reads the
// display PIN from stdin, prints READY once listening, serves the first-generation /play handoff
// with HTTP Digest auth, and plays each approved MP4 through luxairvideo-player.
package main

import (
	"bufio"
	"context"
	"flag"
	"fmt"
	"io"
	"math"
	"net"
	"net/http"
	"os"
	"os/signal"
	"path/filepath"
	"regexp"
	"runtime/debug"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
)

type server struct {
	bindIP                  net.IP
	ctx                     context.Context
	mu                      sync.Mutex
	jobs                    sync.WaitGroup
	auth                    auth
	current                 *session
	links                   map[owner]*reverseLink
	spool, player, deviceID string
	closing                 bool
}

var sessionID = regexp.MustCompile("^[[:alnum:]-]{1,80}$")
var digits = regexp.MustCompile("^PIN ([0-9]{4}|[0-9]{6})$")

func xml(w http.ResponseWriter, fields string) {
	w.Header().Set("Content-Type", "text/x-apple-plist+xml")
	io.WriteString(w, plistHead+fields+plistTail)
}
func (s *server) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	if r.URL.IsAbs() || r.ContentLength > 16384 {
		w.WriteHeader(400)
		return
	}
	route := r.Method + " " + r.URL.Path
	if route == "GET /server-info" {
		xml(w, "<key>deviceid</key><string>"+s.deviceID+"</string><key>features</key><integer>1</integer><key>model</key><string>LuxMIPS1,1</string><key>protovers</key><string>1.0</string><key>srcvers</key><string>130.14</string>")
		return
	}
	switch route {
	case "POST /reverse", "POST /play", "GET /playback-info", "GET /scrub", "POST /rate", "POST /scrub", "POST /stop":
	default:
		w.WriteHeader(http.StatusNotFound)
		return
	}
	peer, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil || !s.auth.permit(w, r, peer) {
		return
	}
	id := r.Header.Get("X-Apple-Session-ID")
	headerID := id != ""
	if id != "" && !sessionID.MatchString(id) {
		w.WriteHeader(400)
		return
	}
	if route == "POST /reverse" {
		s.reverse(w, r, owner{peer, id})
		return
	}
	if route == "POST /play" {
		data, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 16384))
		if err != nil {
			w.WriteHeader(413)
			return
		}
		p, err := parsePlay(r.Header.Get("Content-Type"), data)
		if err != nil {
			w.WriteHeader(400)
			return
		}
		if p.session != "" {
			if !sessionID.MatchString(p.session) || (id != "" && id != p.session) {
				w.WriteHeader(400)
				return
			}
			id = p.session
		}
		src, err := senderURL(p.location, peer)
		// A connection to our own listening address must never nominate a local service.
		if err != nil || peer == r.Context().Value(http.LocalAddrContextKey).(net.Addr).(*net.TCPAddr).IP.String() {
			w.WriteHeader(403)
			return
		}
		s.mu.Lock()
		defer s.mu.Unlock()
		if s.closing || s.current != nil {
			w.WriteHeader(409)
			return
		}
		ctx, cancel := context.WithCancel(s.ctx)
		j := &session{peer: peer, id: id, requireID: headerID, src: src, start: p.start, ticket: token(), decision: make(chan bool, 1), cancel: cancel, commands: make(chan string, 8)}
		s.current = j
		s.jobs.Add(1)
		fmt.Println("REQUEST", j.ticket, j.peer)
		s.eventLocked(j, "loading")
		go s.run(ctx, j)
		w.WriteHeader(200)
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	j := s.current
	// Some AP1 clients send the session in the binary play body only. Their
	// subsequent requests may omit the header; the peer and PIN still have to match.
	if j != nil && (peer != j.peer || ((j.requireID || id != "") && id != j.id)) {
		w.WriteHeader(403)
		return
	}
	switch route {
	case "GET /playback-info":
		if j == nil || !j.ready {
			xml(w, "<key>readyToPlay</key><false/>")
			return
		}
		rate := 1
		if j.paused {
			rate = 0
		}
		d, p := float64(j.duration)/1000, float64(j.position)/1000
		interval := fmt.Sprintf("<array><dict><key>start</key><real>0</real><key>duration</key><real>%.3f</real></dict></array>", d)
		xml(w, fmt.Sprintf("<key>duration</key><real>%.3f</real><key>position</key><real>%.3f</real><key>rate</key><real>%d</real><key>readyToPlay</key><true/><key>playbackBufferEmpty</key><false/><key>playbackBufferFull</key><true/><key>playbackLikelyToKeepUp</key><true/><key>loadedTimeRanges</key>%s<key>seekableTimeRanges</key>%s", d, p, rate, interval, interval))
	case "GET /scrub":
		var d, p int64
		if j != nil && j.ready {
			d = j.duration
			p = j.position
		}
		w.Header().Set("Content-Type", "text/parameters")
		fmt.Fprintf(w, "duration: %.3f\r\nposition: %.3f\r\n", float64(d)/1000, float64(p)/1000)
	case "POST /stop":
		if j != nil {
			j.cancel()
		}
		w.WriteHeader(200)
	default:
		if j == nil || !j.ready {
			w.WriteHeader(409)
			return
		}
		name := "position"
		if route == "POST /rate" {
			name = "value"
		}
		v, err := strconv.ParseFloat(r.URL.Query().Get(name), 64)
		if err != nil || math.IsNaN(v) || math.IsInf(v, 0) || v < 0 {
			w.WriteHeader(400)
			return
		}
		var cmd string
		if name == "value" {
			if v != 0 && v != 1 {
				w.WriteHeader(400)
				return
			}
			cmd = fmt.Sprintf("rate %.0f", v)
		} else {
			if v > float64(j.duration)/1000 {
				w.WriteHeader(400)
				return
			}
			cmd = fmt.Sprintf("seek %d", int64(v*1000))
		}
		select {
		case j.commands <- cmd:
			w.WriteHeader(200)
		default:
			w.WriteHeader(503)
		}
	}
}

type limitedListener struct {
	net.Listener
	slots chan struct{}
	done  <-chan struct{}
}
type countedConn struct {
	net.Conn
	once    sync.Once
	release func()
}

func (c *countedConn) Close() error { err := c.Conn.Close(); c.once.Do(c.release); return err }
func (l limitedListener) Accept() (net.Conn, error) {
	select {
	case l.slots <- struct{}{}:
	case <-l.done:
		return nil, net.ErrClosed
	}
	c, err := l.Listener.Accept()
	if err != nil {
		<-l.slots
		return nil, err
	}
	return &countedConn{Conn: c, release: func() { <-l.slots }}, nil
}

func main() {
	debug.SetMemoryLimit(12 << 20)
	bind := flag.String("listen", "", "literal foreground interface IPv4:port")
	dev := flag.String("deviceid", "", "discovery MAC address")
	spool := flag.String("spool", "", "private writable disk directory")
	flag.Parse()
	addr, port, err := net.SplitHostPort(*bind)
	pn, pe := strconv.Atoi(port)
	ip := net.ParseIP(addr)
	mac, me := net.ParseMAC(*dev)
	di, se := os.Stat(*spool)
	if err != nil || pe != nil || pn < 1 || pn > 65535 || ip.To4() == nil || ip.IsUnspecified() || ip.IsMulticast() || me != nil || len(mac) != 6 || se != nil || !di.IsDir() || di.Mode().Perm()&0077 != 0 || !filepath.IsAbs(*spool) {
		fmt.Fprintln(os.Stderr, "valid -listen IP:port, -deviceid MAC and -spool private absolute directory required")
		os.Exit(2)
	}
	if err = checkSpool(*spool); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	self, err := os.Executable()
	if err != nil {
		panic(err)
	}
	player := filepath.Join(filepath.Dir(self), "luxairvideo-player")
	if err = syscall.Access(player, 1); err != nil {
		fmt.Fprintln(os.Stderr, "missing executable player:", err)
		os.Exit(1)
	}
	scan := bufio.NewScanner(os.Stdin)
	scan.Buffer(make([]byte, 256), 512)
	if !scan.Scan() {
		os.Exit(2)
	}
	m := digits.FindStringSubmatch(scan.Text())
	if m == nil {
		os.Exit(2)
	}
	ctx, cancel := signal.NotifyContext(context.Background(), syscall.SIGTERM, syscall.SIGINT, syscall.SIGHUP)
	defer cancel()
	s := &server{ctx: ctx, bindIP: ip, auth: auth{pin: m[1], nonces: map[string]challenge{}}, links: map[owner]*reverseLink{}, player: player, spool: *spool, deviceID: strings.ToUpper(mac.String())}
	listener, err := net.Listen("tcp4", *bind)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	srv := http.Server{Handler: s, ReadHeaderTimeout: 4 * time.Second, ReadTimeout: 6 * time.Second, WriteTimeout: 6 * time.Second, IdleTimeout: 60 * time.Second, MaxHeaderBytes: 8192}
	go func() {
		for scan.Scan() {
			f := strings.Fields(scan.Text())
			s.mu.Lock()
			if len(f) == 2 && s.current != nil && s.current.ticket == f[1] && (f[0] == "ALLOW" || f[0] == "DENY") {
				select {
				case s.current.decision <- f[0] == "ALLOW":
				default:
				}
			}
			s.mu.Unlock()
		}
		cancel()
	}()
	fmt.Println("READY")
	go func() {
		if err := srv.Serve(limitedListener{listener, make(chan struct{}, 24), ctx.Done()}); err != nil && err != http.ErrServerClosed {
			cancel()
		}
	}()
	<-ctx.Done()
	s.mu.Lock()
	s.closing = true
	for _, link := range s.links {
		link.conn.Close()
	}
	s.mu.Unlock()
	srv.Close()
	s.jobs.Wait()
}
