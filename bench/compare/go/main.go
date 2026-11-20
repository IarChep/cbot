// The rows of lib/bench/bench_core.cpp in Go, for comparison. Single-thread rows run with
// GOMAXPROCS=1 (as one cbot loop); the cross-thread row with GOMAXPROCS=2.
//   go run . [scale]
package main

import (
	"context"
	"fmt"
	"os"
	"runtime"
	"strconv"
	"sync"
	"time"
)

func report(what string, n int, t0 time.Time) {
	fmt.Printf("%-34s %10d ops  %9.1f ns/op\n", what, n, float64(time.Since(t0).Nanoseconds())/float64(n))
}

func main() {
	scale := 1
	if len(os.Args) > 1 {
		scale, _ = strconv.Atoi(os.Args[1])
	}
	runtime.GOMAXPROCS(1)
	n := 1_000_000 * scale
	{
		t0 := time.Now()
		var wg sync.WaitGroup
		wg.Add(n)
		for i := 0; i < n; i++ {
			go func() { wg.Done() }()
		}
		wg.Wait()
		report("spawn: 1e6 alive at once", n, t0)
	}
	{
		t0 := time.Now()
		for i := 0; i < n; i += 64 {
			var wg sync.WaitGroup
			wg.Add(64)
			for k := 0; k < 64; k++ {
				go func() { wg.Done() }()
			}
			wg.Wait()
		}
		report("spawn: batches of 64", n, t0)
	}
	{
		a, b := make(chan struct{}), make(chan struct{})
		half := n / 2
		done := make(chan struct{})
		t0 := time.Now()
		go func() {
			for i := 0; i < half; i++ {
				<-a
				b <- struct{}{}
			}
			done <- struct{}{}
		}()
		go func() {
			for i := 0; i < half; i++ {
				<-b
				if i+1 < half {
					a <- struct{}{}
				}
			}
			done <- struct{}{}
		}()
		a <- struct{}{}
		<-done
		<-done
		report("event ping-pong (per hand-off)", n, t0)
	}
	{
		ch := make(chan int, 64)
		t0 := time.Now()
		go func() {
			for i := 0; i < n; i++ {
				ch <- i
			}
			close(ch)
		}()
		sum := 0
		for v := range ch {
			sum += v
		}
		if sum != n*(n-1)/2 {
			panic("sum")
		}
		report("channel<int>(64) send+recv", n, t0)
	}
	nt := 200_000 * scale
	{
		ctx, cancel := context.WithCancel(context.Background())
		var wg sync.WaitGroup
		wg.Add(nt)
		t0 := time.Now()
		for i := 0; i < nt; i++ {
			go func() {
				t := time.NewTimer(time.Hour)
				select {
				case <-t.C:
				case <-ctx.Done():
					t.Stop()
				}
				wg.Done()
			}()
		}
		time.Sleep(time.Millisecond)
		cancel()
		wg.Wait()
		report("timer: sleep + cancel", nt, t0)
	}
	{
		var wg sync.WaitGroup
		wg.Add(nt)
		t0 := time.Now()
		for i := 0; i < nt; i++ {
			go func() { time.Sleep(time.Millisecond); wg.Done() }()
		}
		wg.Wait()
		report("timer: sleep 1 ms, fires", nt, t0)
	}
	{
		t0 := time.Now()
		sum := 0
		for i := 0; i < nt; i++ {
			ctx, cancel := context.WithTimeout(context.Background(), time.Hour)
			if ctx.Err() == nil {
				sum++
			}
			cancel()
		}
		if sum != nt {
			panic("timeout")
		}
		report("timeout(1h, ready value)", nt, t0)
	}
	nm := 10_000_000 * scale
	{
		var m sync.Mutex
		c := 0
		t0 := time.Now()
		for i := 0; i < nm; i++ {
			m.Lock()
			c++
			m.Unlock()
		}
		report("mutex lock+unlock", nm, t0)
	}
	runtime.GOMAXPROCS(2)
	nr := 200_000 * scale
	{
		type req struct {
			v     int
			reply chan int
		}
		reqs := make(chan req)
		go func() {
			for r := range reqs {
				r.reply <- r.v + 1
			}
		}()
		t0 := time.Now()
		sum := 0
		for k := 0; k < nr; k++ {
			r := req{k, make(chan int, 1)}
			reqs <- r
			sum += <-r.reply
		}
		close(reqs)
		report("cross-thread round trip (GOMAXPROCS=2)", nr, t0)
	}
	{ // the same with each side locked to its own OS thread: a real thread hop every time
		type req struct {
			v     int
			reply chan int
		}
		reqs := make(chan req)
		go func() {
			runtime.LockOSThread()
			for r := range reqs {
				r.reply <- r.v + 1
			}
		}()
		done := make(chan struct{})
		go func() {
			runtime.LockOSThread()
			t0 := time.Now()
			sum := 0
			for k := 0; k < nr; k++ {
				r := req{k, make(chan int, 1)}
				reqs <- r
				sum += <-r.reply
			}
			close(reqs)
			report("cross-thread round trip (locked threads)", nr, t0)
			close(done)
		}()
		<-done
	}
}
