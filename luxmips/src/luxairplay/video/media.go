// SPDX-License-Identifier: GPL-2.0-only

// Fetching the sender's MP4 into the private spool (sender address only, no redirects, size
// capped) and running one playback session in luxairvideo-player.
package main

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"strconv"
	"strings"
	"syscall"
	"time"
)

const maxMedia = 128 << 20

func senderURL(raw, peer string) (*url.URL, error) {
	u, err := url.ParseRequestURI(raw)
	if err != nil || u.Scheme != "http" || u.User != nil || u.Hostname() != peer || u.Fragment != "" || u.Opaque != "" {
		return nil, errors.New("sender HTTP URL required")
	}
	port, err := strconv.Atoi(u.Port())
	if err != nil || port < 1024 || port > 65535 || u.Host != net.JoinHostPort(peer, strconv.Itoa(port)) {
		return nil, errors.New("sender media port required")
	}
	return u, nil
}

// Dial the authenticated peer's exact numeric IP even when proxy environment
// variables are set. Refuse redirects and hand only a private file to the decoder.
func fetch(ctx context.Context, src *url.URL, dst *os.File, bindIP net.IP) error {
	transport := &http.Transport{DialContext: (&net.Dialer{Timeout: 4 * time.Second, LocalAddr: &net.TCPAddr{IP: bindIP}}).DialContext, DisableCompression: true, DisableKeepAlives: true, ResponseHeaderTimeout: 6 * time.Second, MaxResponseHeaderBytes: 8192}
	client := http.Client{Transport: transport, Timeout: 3 * time.Minute, CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}
	req, err := http.NewRequestWithContext(ctx, "GET", src.String(), nil)
	if err != nil {
		return err
	}
	resp, err := client.Do(req)
	if err != nil {
		return errors.New("media connection failed")
	}
	defer resp.Body.Close()
	limit, err := spoolLimit(dst)
	if err != nil {
		return err
	}
	if resp.StatusCode != 200 || resp.ContentLength > limit || resp.ContentLength == 0 {
		return errors.New("media response refused")
	}
	n, err := io.Copy(dst, io.LimitReader(resp.Body, limit+1))
	if err != nil || n < 8 || n > limit {
		return errors.New("incomplete or oversized MP4")
	}
	return nil
}

// Account for both the board's volatile root mounts and a nearly full F2FS.
func spoolLimit(f *os.File) (int64, error) {
	var fs syscall.Statfs_t
	if err := syscall.Fstatfs(int(f.Fd()), &fs); err != nil {
		return 0, err
	}
	free := int64(fs.Bavail) * int64(fs.Bsize)
	limit := min(int64(maxMedia), free-(16<<20))
	if fs.Type == 0x01021994 || uint32(fs.Type) == 0x858458f6 || limit < 8 {
		return 0, errors.New("spool requires a disk filesystem with over 16 MiB free")
	}
	return limit, nil
}

func checkSpool(dir string) error {
	f, err := os.CreateTemp(dir, "check-*")
	if err != nil {
		return err
	}
	defer f.Close()
	if err = os.Remove(f.Name()); err != nil {
		return err
	}
	_, err = spoolLimit(f)
	return err
}

type session struct {
	peer, id, ticket         string
	src                      *url.URL
	start                    float64
	decision                 chan bool
	cancel                   context.CancelFunc
	commands                 chan string
	requireID, ready, paused bool
	duration, position       int64 // ms, reported by the native presentation loop
}

func (s *server) run(ctx context.Context, j *session) {
	defer s.jobs.Done()
	defer func() {
		j.cancel()
		s.mu.Lock()
		if s.current == j {
			s.current = nil
			s.eventLocked(j, "stopped")
			fmt.Println("IDLE")
		}
		s.mu.Unlock()
	}()
	select {
	case allow := <-j.decision:
		if !allow {
			return
		}
	case <-ctx.Done():
		return
	case <-time.After(30 * time.Second):
		return
	}
	f, err := os.CreateTemp(s.spool, "clip-*.mp4")
	if err != nil {
		return
	}
	defer f.Close()
	if err := os.Remove(f.Name()); err != nil {
		return
	}
	err = fetch(ctx, j.src, f, s.bindIP)
	if err != nil {
		fmt.Fprintln(os.Stderr, "luxairvideo: media download failed")
		return
	}
	cmd := exec.CommandContext(ctx, s.player, "/proc/self/fd/3")
	cmd.ExtraFiles = []*os.File{f}
	cmd.Env = append(os.Environ(), "AIRVIDEO_START="+strconv.FormatFloat(j.start, 'g', -1, 64), "LUXPLAY_LOG=/dev/null")
	cmd.Stderr = os.Stderr
	// Show the previous VT and release the decoder on regular cancellation.
	cmd.SysProcAttr = &syscall.SysProcAttr{Pdeathsig: syscall.SIGTERM}
	cmd.Cancel = func() error { return cmd.Process.Signal(syscall.SIGTERM) }
	cmd.WaitDelay = 2 * time.Second
	input, err := cmd.StdinPipe()
	if err != nil {
		return
	}
	output, err := cmd.StdoutPipe()
	if err != nil {
		input.Close()
		return
	}
	if err = cmd.Start(); err != nil {
		input.Close()
		output.Close()
		return
	}
	writerDone := make(chan struct{})
	go func() {
		defer close(writerDone)
		defer input.Close()
		for {
			select {
			case line := <-j.commands:
				if _, err := fmt.Fprintln(input, line); err != nil {
					return
				}
			case <-ctx.Done():
				return
			}
		}
	}()
	scan := bufio.NewScanner(output)
	for scan.Scan() {
		fields := strings.Fields(scan.Text())
		if len(fields) != 4 || fields[0] != "CLOCK" {
			continue
		}
		dur, de := strconv.ParseInt(fields[1], 10, 64)
		pos, pe := strconv.ParseInt(fields[2], 10, 64)
		if de != nil || pe != nil || dur <= 0 || pos < 0 || pos > dur {
			continue
		}
		paused := fields[3] == "0"
		s.mu.Lock()
		if !j.ready || j.paused != paused {
			state := "playing"
			if paused {
				state = "paused"
			}
			s.eventLocked(j, state)
		}
		j.ready = true
		j.duration = dur
		j.position = pos
		j.paused = paused
		s.mu.Unlock()
	}
	err = cmd.Wait()
	j.cancel()
	<-writerDone
	if err != nil && !errors.Is(err, context.Canceled) {
		fmt.Fprintln(os.Stderr, "luxairvideo: player exited:", err)
	}
}
