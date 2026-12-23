// SPDX-License-Identifier: GPL-2.0-or-later

package lzraven

// The states: 0 to 8 follow a literal, 9 to 13 a match.
const (
	states     = 14
	firstMatch = 9
)

// literalContext is how a literal is coded in each state: 0 to 2 against the byte at the last
// distance (a match was just before, one bank a depth), 3 and 4 on its own.
var literalContext = [states]uint8{4, 3, 3, 2, 1, 2, 1, 2, 1, 0, 0, 0, 0, 0}

// afterLiteral is the state after a literal.
var afterLiteral = [states]uint8{0, 0, 0, 1, 3, 1, 5, 2, 7, 4, 6, 8, 4, 6}

// ladder is the contexts of a long length.
type ladder struct {
	escape10, escape14 cdf
	second             [4]cdf
}

// model is what adapts, over all the blocks of a stream.
type model struct {
	isMatch [states][4]uint16
	command [states]cdf

	matchedHigh [3][4][16]cdf
	matchedLow  [3][16]cdf
	plainHigh   [4][4]cdf
	plainLow    [4][4][16]cdf

	matchFirst [7][4]cdf
	matchLen   ladder
	repShort   [4]cdf
	repFirst   [4]cdf
	repLen     ladder
	distance   [7][2]cdf

	state     uint
	reps      [4]int
	lastBlock int64 // the length of the last coded block
}

var uniform, literalCommands, matchCommands = func() (u, l, m cdf) {
	var e [16]uint16
	for i := range e {
		e[i] = uint16(1024 * (i + 1))
	}
	u = makeCDF(e)
	counts := func(likely ...int) cdf {
		n := [16]uint16{1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1}
		for _, i := range likely {
			n[i] = 17
		}
		sum := uint16(0)
		for i := range e {
			sum += n[i] * 256
			e[i] = sum
		}
		return makeCDF(e)
	}
	return u, counts(0, 7, 8), counts(0, 1, 2)
}()

var freshModel = func() *model {
	m := &model{reps: [4]int{1, 1, 1, 1}}
	for s := range m.isMatch {
		for i := range m.isMatch[s] {
			m.isMatch[s][i] = probScale / 2
		}
		m.command[s] = literalCommands
		if s >= firstMatch {
			m.command[s] = matchCommands
		}
	}
	fill := func(cs []cdf) {
		for i := range cs {
			cs[i] = uniform
		}
	}
	for i := range m.matchedHigh {
		for j := range m.matchedHigh[i] {
			fill(m.matchedHigh[i][j][:])
		}
		fill(m.matchedLow[i][:])
	}
	for i := range m.plainHigh {
		fill(m.plainHigh[i][:])
		for j := range m.plainLow[i] {
			fill(m.plainLow[i][j][:])
		}
	}
	for i := range m.matchFirst {
		fill(m.matchFirst[i][:])
		fill(m.distance[i][:])
	}
	fill(m.repShort[:])
	fill(m.repFirst[:])
	for _, l := range []*ladder{&m.matchLen, &m.repLen} {
		l.escape10, l.escape14 = uniform, uniform
		fill(l.second[:])
	}
	return m
}()

// after is the next state: of the two, by whether this one follows a literal or a match.
func (m *model) after(literal, match uint) {
	if m.state < firstMatch {
		m.state = literal
	} else {
		m.state = match
	}
}

// repeat is the distance in the slot, moved to the front.
func (m *model) repeat(slot uint) int {
	r := m.reps[slot&3]
	copy(m.reps[1:slot&3+1], m.reps[:slot&3])
	m.reps[0] = r
	return r
}
