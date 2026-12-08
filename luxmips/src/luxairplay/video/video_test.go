// SPDX-License-Identifier: GPL-2.0-only

// Unit tests: fetch never follows redirects, Digest nonces are single-use, PIN lengths.
package main

import (
	"context"
	"fmt"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"sync/atomic"
	"testing"
)

func TestRedirectIsNeverFollowed(t *testing.T) {
	var hits atomic.Int32
	other := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { hits.Add(1) }))
	defer other.Close()
	origin := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { http.Redirect(w, r, other.URL, 302) }))
	defer origin.Close()
	u, err := senderURL(origin.URL, "127.0.0.1")
	if err != nil {
		t.Fatal(err)
	}
	f, err := os.CreateTemp(t.TempDir(), "media")
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	if fetch(context.Background(), u, f, net.ParseIP("127.0.0.1")) == nil || hits.Load() != 0 {
		t.Fatal("redirect followed or accepted")
	}
}
func TestLegacyDigestSingleUse(t *testing.T) {
	a := auth{pin: "846731", nonces: map[string]challenge{}}
	r := httptest.NewRequest("GET", "/playback-info", nil)
	r.Header.Set("User-Agent", "MediaControl/1.0")
	w := httptest.NewRecorder()
	if a.permit(w, r, "127.0.0.1") {
		t.Fatal("unauthenticated")
	}
	header := w.Header()["WWW-Authenticate"][0]
	nonce := digestFields(header)["nonce"]
	if nonce == "" || strings.Contains(header, "qop") {
		t.Fatal("unexpected challenge")
	}
	response := hash(hash("AirPlay:AirPlay:846731") + ":" + nonce + ":" + hash("GET:/playback-info"))
	r.Header.Set("Authorization", fmt.Sprintf(`Digest username="AirPlay",realm="AirPlay",nonce="%s",uri="/playback-info",response="%s"`, nonce, response))
	if !a.permit(httptest.NewRecorder(), r, "127.0.0.1") || a.permit(httptest.NewRecorder(), r, "127.0.0.1") {
		t.Fatal("single-use nonce failed")
	}
}

func TestSupervisorPINLengths(t *testing.T) {
	for _, tc := range []struct {
		line string
		want string
	}{
		{"PIN 0007", "0007"},
		{"PIN 120067", "120067"},
		{"PIN 12345", ""},
		{"PIN 123A", ""},
		{"PIN 1234567", ""},
	} {
		match := digits.FindStringSubmatch(tc.line)
		if tc.want == "" && match != nil || tc.want != "" && (match == nil || match[1] != tc.want) {
			t.Fatalf("unexpected parse for %q", tc.line)
		}
	}
}
