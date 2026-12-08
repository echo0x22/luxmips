// SPDX-License-Identifier: GPL-2.0-only

// Parsing /play bodies: text/parameters or a flat binary plist, bounded before any allocation.
package main

import (
	"encoding/binary"
	"errors"
	"math"
	"mime"
	"strconv"
	"strings"
)

var badPlay = errors.New("invalid play parameters")

type playRequest struct {
	location, session string
	start             float64
}

// bplist00 object table, restricted to /play's flat dictionary. Never recursively
// materialize sender objects or size an allocation from their lengths.
func plistFields(data []byte) (map[string]string, error) {
	if len(data) < 40 || string(data[:8]) != "bplist00" {
		return nil, badPlay
	}
	trailer := data[len(data)-32:]
	w, rw := int(trailer[6]), int(trailer[7])
	count, root, table := binary.BigEndian.Uint64(trailer[8:]), binary.BigEndian.Uint64(trailer[16:]), binary.BigEndian.Uint64(trailer[24:])
	if w < 1 || w > 8 || rw < 1 || rw > 8 || count == 0 || count > 512 || root >= count || table < 8 || table > uint64(len(data)-32) || count*uint64(w) > uint64(len(data)-32)-table {
		return nil, badPlay
	}
	num := func(p []byte) uint64 {
		var n uint64
		for _, b := range p {
			n = n<<8 | uint64(b)
		}
		return n
	}
	object := func(ref uint64) (byte, []byte, int, bool) {
		if ref >= count {
			return 0, nil, 0, false
		}
		idx := int(table) + int(ref)*w
		off := num(data[idx : idx+w])
		if off < 8 || off >= table {
			return 0, nil, 0, false
		}
		tag := data[off]
		tail := data[off+1 : table]
		n := int(tag & 15)
		if n == 15 && tag>>4 != 2 && tag>>4 != 1 {
			if len(tail) < 2 || tail[0]>>4 != 1 || tail[0]&15 > 2 {
				return 0, nil, 0, false
			}
			width := 1 << (tail[0] & 15)
			if width > len(tail)-1 {
				return 0, nil, 0, false
			}
			size := num(tail[1 : 1+width])
			if size > uint64(len(data)) {
				return 0, nil, 0, false
			}
			n = int(size)
			tail = tail[1+width:]
		}
		return tag >> 4, tail, n, true
	}
	ascii := func(ref uint64) (string, bool) {
		tag, p, n, ok := object(ref)
		if !ok || tag != 5 || n > len(p) {
			return "", false
		}
		return string(p[:n]), true
	}
	tag, refs, n, ok := object(root)
	if !ok || tag != 13 || n > 64 || 2*n*rw > len(refs) {
		return nil, badPlay
	}
	m := map[string]string{}
	for i := 0; i < n; i++ {
		key, ok := ascii(num(refs[i*rw : (i+1)*rw]))
		if !ok {
			return nil, badPlay
		}
		ref := num(refs[(n+i)*rw : (n+i+1)*rw])
		if _, seen := m[key]; seen {
			return nil, badPlay
		}
		switch key {
		case "Content-Location", "X-Apple-Session-ID":
			s, ok := ascii(ref)
			if !ok {
				return nil, badPlay
			}
			m[key] = s
		case "Start-Position":
			t, p, n, ok := object(ref)
			if !ok || n > 3 || 1<<n > len(p) {
				return nil, badPlay
			}
			var f float64
			switch {
			case t == 2 && n == 2:
				f = float64(math.Float32frombits(binary.BigEndian.Uint32(p)))
			case t == 2 && n == 3:
				f = math.Float64frombits(binary.BigEndian.Uint64(p))
			case t == 1:
				f = float64(num(p[:1<<n]))
			default:
				return nil, badPlay
			}
			m[key] = strconv.FormatFloat(f, 'g', -1, 64)
		}
	}
	return m, nil
}
func parsePlay(kind string, data []byte) (playRequest, error) {
	var p playRequest
	kind, _, err := mime.ParseMediaType(kind)
	if err != nil {
		return p, badPlay
	}
	fields := map[string]string{}
	switch kind {
	case "application/x-apple-binary-plist":
		fields, err = plistFields(data)
		if err != nil {
			return p, err
		}
	case "text/parameters":
		for _, line := range strings.Split(string(data), "\n") {
			if line = strings.TrimSpace(line); line == "" {
				continue
			}
			k, v, ok := strings.Cut(line, ":")
			if !ok {
				return p, badPlay
			}
			if _, dup := fields[k]; dup {
				return p, badPlay
			}
			fields[k] = strings.TrimSpace(v)
		}
	default:
		return p, badPlay
	}
	p.location = fields["Content-Location"]
	p.session = fields["X-Apple-Session-ID"]
	if p.location == "" {
		return p, badPlay
	}
	if v, ok := fields["Start-Position"]; ok {
		p.start, err = strconv.ParseFloat(v, 64)
		if err != nil || math.IsNaN(p.start) || p.start < 0 || p.start > 1 {
			return p, badPlay
		}
	}
	return p, nil
}
