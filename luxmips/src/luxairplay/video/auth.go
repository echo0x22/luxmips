// SPDX-License-Identifier: GPL-2.0-only

// HTTP Digest authentication with the display PIN: single-use nonces, at most 10 failures a minute.
package main

import (
	"crypto/md5" // Classic AirPlay HTTP Digest, not a password store.
	"crypto/rand"
	"crypto/subtle"
	"encoding/hex"
	"fmt"
	"net/http"
	"strconv"
	"strings"
	"sync"
	"time"
)

func token() string {
	var b [16]byte
	if _, err := rand.Read(b[:]); err != nil {
		panic(err)
	}
	return hex.EncodeToString(b[:])
}

func hash(s string) string { return fmt.Sprintf("%x", md5.Sum([]byte(s))) }

// Parse only Digest tokens and quoted strings. Reject duplicates and trailing garbage.
func digestFields(s string) map[string]string {
	scheme, s, _ := strings.Cut(s, " ")
	if !strings.EqualFold(scheme, "Digest") {
		return nil
	}
	m := map[string]string{}
	for strings.TrimSpace(s) != "" {
		key, rest, ok := strings.Cut(strings.TrimSpace(s), "=")
		key = strings.ToLower(strings.TrimSpace(key))
		if !ok || key == "" || strings.ContainsAny(key, ", \"\t") {
			return nil
		}
		rest = strings.TrimSpace(rest)
		var v string
		if strings.HasPrefix(rest, "\"") {
			tail := rest[1:]
			i := strings.IndexByte(tail, '"')
			if i < 0 {
				return nil
			}
			v = tail[:i]
			rest = strings.TrimSpace(tail[i+1:])
			if rest != "" && rest[0] != ',' {
				return nil
			}
		} else {
			i := strings.IndexByte(rest, ',')
			if i < 0 {
				i = len(rest)
			}
			v = strings.TrimSpace(rest[:i])
			rest = rest[i:]
		}
		if _, dup := m[key]; dup {
			return nil
		}
		m[key] = v
		s = strings.TrimPrefix(rest, ",")
	}
	return m
}

type challenge struct {
	legacy  bool
	peer    string
	expires time.Time
	count   uint64
	cnonce  string
}
type auth struct {
	sync.Mutex
	pin      string
	nonces   map[string]challenge
	failures int
	reset    time.Time
}

func (a *auth) permit(w http.ResponseWriter, r *http.Request, peer string) bool {
	a.Lock()
	defer a.Unlock()
	now := time.Now()
	if !now.Before(a.reset) {
		a.failures = 0
		a.reset = now.Add(time.Minute)
	}
	if a.failures >= 10 {
		http.Error(w, "retry later", 429)
		return false
	}
	h := r.Header.Get("Authorization")
	f := digestFields(h)
	n, exists := a.nonces[f["nonce"]]
	goodNonce := exists && n.peer == peer && now.Before(n.expires)
	if goodNonce && f["realm"] == "AirPlay" && f["username"] != "" && f["uri"] == r.RequestURI && (f["algorithm"] == "" || strings.EqualFold(f["algorithm"], "MD5")) {
		ha1 := hash(f["username"] + ":AirPlay:" + a.pin)
		ha2 := hash(r.Method + ":" + r.RequestURI)
		if n.legacy && f["qop"] == "" {
			want := hash(ha1 + ":" + f["nonce"] + ":" + ha2)
			if subtle.ConstantTimeCompare([]byte(strings.ToLower(f["response"])), []byte(want)) == 1 {
				delete(a.nonces, f["nonce"])
				return true
			}
		}
		nc, err := strconv.ParseUint(f["nc"], 16, 32)
		if !n.legacy && f["qop"] == "auth" && len(f["nc"]) == 8 && err == nil && nc > n.count && f["cnonce"] != "" && (n.count == 0 || n.cnonce == f["cnonce"]) {
			want := hash(strings.Join([]string{ha1, f["nonce"], f["nc"], f["cnonce"], "auth", ha2}, ":"))
			if subtle.ConstantTimeCompare([]byte(strings.ToLower(f["response"])), []byte(want)) == 1 {
				n.count = nc
				n.cnonce = f["cnonce"]
				a.nonces[f["nonce"]] = n
				return true
			}
		}
	}
	if h != "" && goodNonce {
		a.failures++
	}
	for k, n := range a.nonces {
		if !now.Before(n.expires) {
			delete(a.nonces, k)
		}
	}
	if len(a.nonces) >= 128 {
		for k := range a.nonces {
			delete(a.nonces, k)
			break
		}
	}
	nonce := token()
	// Apple's documented MediaControl exchange predates qop. Consume those
	// nonces once; modern Digest clients can reuse one with increasing nc.
	legacy := strings.HasPrefix(r.UserAgent(), "MediaControl/")
	a.nonces[nonce] = challenge{peer: peer, legacy: legacy, expires: now.Add(2 * time.Minute)}
	header := fmt.Sprintf("Digest realm=\"AirPlay\", nonce=\"%s\"", nonce)
	if !legacy {
		header += ", qop=\"auth\", algorithm=MD5"
	}
	// Some legacy clients compare header names case-sensitively.
	w.Header()["WWW-Authenticate"] = []string{header}
	w.WriteHeader(http.StatusUnauthorized)
	return false
}
