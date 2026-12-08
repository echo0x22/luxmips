// SPDX-License-Identifier: GPL-2.0-only

// The /reverse connection (PTTH/1.0 upgrade): the sender's channel for playback state events.
package main

import (
	"bufio"
	"fmt"
	"net"
	"net/http"
	"strings"
	"time"
)

type owner struct{ peer, id string }
type reverseLink struct {
	conn   net.Conn
	done   chan struct{}
	events chan string
}

const plistHead = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><plist version=\"1.0\"><dict>"
const plistTail = "</dict></plist>"

func (s *server) eventLocked(j *session, state string) {
	link := s.links[owner{j.peer, j.id}]
	if link == nil {
		return
	}
	select {
	case link.events <- state:
	default:
		link.conn.Close()
	}
}
func (s *server) reverse(w http.ResponseWriter, r *http.Request, key owner) {
	if key.id == "" || !strings.EqualFold(r.Header.Get("Upgrade"), "PTTH/1.0") {
		http.Error(w, "PTTH/1.0 and session required", 400)
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closing || len(s.links) >= 8 {
		w.WriteHeader(503)
		return
	}
	conn, rw, err := w.(http.Hijacker).Hijack()
	if err != nil {
		return
	}
	if old := s.links[key]; old != nil {
		close(old.done)
		old.conn.Close()
	}
	link := &reverseLink{conn, make(chan struct{}), make(chan string, 8)}
	s.links[key] = link
	s.jobs.Add(1)
	go func() {
		defer s.jobs.Done()
		defer func() {
			conn.Close()
			s.mu.Lock()
			if s.links[key] == link {
				delete(s.links, key)
			}
			s.mu.Unlock()
		}()
		conn.SetDeadline(time.Now().Add(3 * time.Second))
		if _, err := rw.WriteString("HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\nUpgrade: PTTH/1.0\r\n\r\n"); err != nil || rw.Flush() != nil {
			return
		}
		for {
			select {
			case state := <-link.events:
				body := plistHead + "<key>category</key><string>video</string><key>state</key><string>" + state + "</string><key>sessionID</key><integer>1</integer>" + plistTail
				conn.SetDeadline(time.Now().Add(4 * time.Second))
				if _, err := fmt.Fprintf(conn, "POST /event HTTP/1.1\r\nX-Apple-Session-ID: %s\r\nContent-Type: application/x-apple-plist\r\nContent-Length: %d\r\n\r\n%s", key.id, len(body), body); err != nil {
					return
				}
				if !ack(rw.Reader) {
					return
				}
			case <-link.done:
				return
			case <-s.ctx.Done():
				return
			case <-time.After(10 * time.Minute):
				return
			}
		}
	}()
}

// PTTH acknowledges with an empty HTTP 200. Bound acknowledgement header size.
func ack(r *bufio.Reader) bool {
	line, err := r.ReadSlice('\n')
	if err != nil || !strings.HasPrefix(string(line), "HTTP/1.1 200 ") {
		return false
	}
	for n := 0; n < 8192; {
		line, err = r.ReadSlice('\n')
		if err != nil {
			return false
		}
		n += len(line)
		if string(line) == "\r\n" {
			return true
		}
	}
	return false
}
