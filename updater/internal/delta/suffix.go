package delta

// suffixArray includes the empty suffix at rank zero. The 16 MiB window
// bound lets us use int32 throughout. Each recursive text is at most half
// the size of its parent, so one shared bucket array suffices at all depths.
func suffixArray(text []byte) []int32 {
	n := len(text)
	sa := make([]int32, n+1)
	sa[0] = int32(n)
	if n > 0 {
		sais(text, sa[1:], 256, make([]int32, max(256, n/2)))
	}
	return sa
}

// sais sorts nonempty suffixes by induced sorting (Nong, Zhang and Chan).
// The implicit empty suffix is S-type and smaller than any symbol. All
// other suffixes are S-type if smaller than their successor, L otherwise.
// LMS positions (an L to S transition) cannot be adjacent.
func sais[T byte | int32](text []T, sa []int32, alphabet int, work []int32) {
	n := len(text)
	small := make([]bool, n)
	for i := n - 2; i >= 0; i-- {
		small[i] = text[i] < text[i+1] || text[i] == text[i+1] && small[i+1]
	}
	lms := func(i int32) bool { return i > 0 && small[i] && !small[i-1] }
	bucket := work[:alphabet]
	reset := func(ends bool) {
		clear(bucket)
		for _, c := range text {
			bucket[c]++
		}
		var total int32
		for i, count := range bucket {
			bucket[i] = total
			total += count
			if ends {
				bucket[i] = total
			}
		}
	}
	// Place LMS seeds at bucket tails. First sort LMS substrings using
	// text order, then sort full suffixes using the recursively sorted seeds.
	induce := func(seeds []int32) {
		for i := len(seeds); i < n; i++ {
			sa[i] = -1
		}
		reset(true)
		put := func(p int32) {
			c := text[p]
			bucket[c]--
			sa[bucket[c]] = p
		}
		if seeds == nil {
			for i := n - 1; i > 0; i-- {
				if lms(int32(i)) {
					put(int32(i))
				}
			}
		} else {
			// Seed i can only move right or stay at i in the full array.
			for i := len(seeds) - 1; i >= 0; i-- {
				p := seeds[i]
				sa[i] = -1
				put(p)
			}
		}
		// Induce L predecessors from the front, starting with the
		// predecessor of the implicit empty suffix.
		reset(false)
		last := text[n-1]
		sa[bucket[last]] = int32(n - 1)
		bucket[last]++
		for _, p := range sa {
			if p > 0 && !small[p-1] {
				c := text[p-1]
				sa[bucket[c]] = p - 1
				bucket[c]++
			}
		}
		// Induce S predecessors from the back.
		reset(true)
		for i := n - 1; i >= 0; i-- {
			if p := sa[i]; p > 0 && small[p-1] {
				put(p - 1)
			}
		}
	}
	induce(nil)
	m := 0
	for _, p := range sa {
		if lms(p) {
			sa[m] = p
			m++
		}
	}
	if m == 0 {
		return
	}
	// Compare through the next LMS symbol (inclusive). Each substring
	// participates in at most two comparisons.
	equal := func(a, b int32) bool {
		for d := int32(0); a+d < int32(n) && b+d < int32(n); d++ {
			if text[a+d] != text[b+d] || small[a+d] != small[b+d] {
				return false
			}
			if d > 0 && lms(a+d) {
				return true
			}
		}
		return false
	}
	// Store names by half-position after the sorted list. Compact them
	// backwards into the tail so the recursive output can use the front.
	names := sa[m:]
	classes := 0
	for i, p := range sa[:m] {
		if i == 0 || !equal(sa[i-1], p) {
			classes++
		}
		names[p/2] = int32(classes - 1)
	}
	reduced := sa[n-m:]
	if classes < m {
		j := m
		for i := n - 1; i > 0; i-- {
			if lms(int32(i)) {
				j--
				reduced[j] = names[i/2]
			}
		}
		sais(reduced, sa[:m], classes, work)
		j = 0
		for i := 1; i < n; i++ {
			if lms(int32(i)) {
				reduced[j] = int32(i)
				j++
			}
		}
		for i, p := range sa[:m] {
			sa[i] = reduced[p]
		}
	}
	induce(sa[:m])
}
