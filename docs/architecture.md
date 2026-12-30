# How NX2Phone works

Project maintainer: EreCore (Dean Schroeder)

NX2Phone is a homebrew program (NRO) that runs inside the process of a game. It brings its own Linux kernel as a
library and executes the programs of LineageOS directly on the CPU. Nothing is emulated: the console's cores run the
same AArch64 code as a phone's, and the GPU draws through OpenGL ES.

```
LineageOS 24 (Android 17): init, SurfaceFlinger, Zygote, system server, apps
        │ system calls (svc, rewritten when a file is loaded)
rt/     runtime: programs, threads, memory, signals, ELF loader
        │
kernel/ Linux 6.18 as a library (LKL): files, binder, network, input, /dev/nx2gfx
        │
host/   the console (horizon) or the simulator (sim)          gfx/  graphics
```

`stage/` is the program around it: screen, start animation, control, memory watcher, apps from the card, updates.
`guest/` has the services that a manufacturer would supply: composer, buffers, sound, keys, sensors, Wi-Fi.

## One process, one address space

The game's process is the only one we have. Every program of the phone lives in it, next to the kernel.

- **No page faults reach us.** What is mapped has to be there completely, so files are read and memory is filled when
  they are mapped. There is no swapping and no memory that appears when it is touched. [memory.md](memory.md) says what
  that costs and what we do about it.
- **A `fork` copies nothing at first.** Parent and child take turns on the same addresses until the child starts a
  program of its own, or gets its own copy.
- **Programs are not protected from each other** the way they are on a phone. That is why nobody should do banking on it.
- **Code cannot be written at run time.** JIT compilers have to be off. Java is compiled in advance (`tools/art`,
  `nx2-compile.sh`), and browsers interpret JavaScript.

## Loading code (`rt/elf`)

The console maps code only as a whole image, but Android's dynamic linker maps a library segment by segment into a
place it has reserved. So the whole image is made with the first segment, and each later `mmap` finds its contents in
place. While an image is made, `svc` and a few other instructions are replaced by jumps into the runtime. What has been
prepared on the PC (`tools/disk/prepare.c`) skips that step.

The console allows 4096 such images for everything. Libraries that always come together are therefore joined into one
(`nx2_libraries.txt`). An image that several programs use is kept in a store and given back when memory gets short.

## Wrong pointers (`host/include/nx2h_pages.h`)

No exception reaches us, so a single wrong pointer in a system call would end the game. For each page the runtime notes
whether a guest may touch it, and every copy between kernel and guest asks first; a wrong pointer becomes `EFAULT`, as
on any Linux.

Asking takes no lock. Whoever takes a page away first removes the right and then waits for the copies that are under
way, one page each at most. A copy never waits for anybody. So there is no order of locks to keep, and a copy may happen
while the kernel's only CPU is held.

## Fibers (`rt/proc/fiber.h`)

The console gives a process 128 threads, and the phone has more than 1,000. Almost all of them wait. A thread of the
phone is therefore a *fiber*: a stack of its own and its saved registers. Fibers that compute run on a few host threads,
the *workers*. A fiber that waits is put aside, and the worker takes the next one.

- **States:** ready, running, parked, dead. A fiber is always in exactly one place: in the ready queue, on a worker, in
  one wait queue, or dead.
- **Waking before the sleeper is gone** cannot happen: the lock of a wait queue is released only after the registers are
  saved, by the fiber that follows on that worker.
- **Several wakers at once** (a wake-up, a time limit, a signal) all take the lock of the same bucket first. Whoever
  removes the fiber has won, the others do nothing. Fiber structures are reused but never freed, and each wait has a
  number, so a time limit that comes too late recognises itself.
- **Direct hand-over:** when the kernel wakes one task and goes to sleep itself, the worker goes straight to the woken
  fiber.
- **Turns:** the console lets a thread run until it waits. `rt/proc/turns.c` makes threads that only compute take turns,
  by the nice values that Android gives them.

## Graphics (`gfx/`, `guest/egl`, `guest/gralloc`, `guest/composer`)

Apps call an EGL and GLES library of ours. It passes the calls through `/dev/nx2gfx` to the console's driver, with one
context per app and shared images between them. SurfaceFlinger puts the picture together with the GPU, too. Vulkan is not
offered to apps.

## Memory watcher and app mode (`stage/memory.c`, `stage/front.c`)

While an app is open, NX2Phone ends the programs that it does not need. What plays, downloads or is used by the app
stays. The home screen only sleeps. If memory still gets short, programs go in the order in which they can be missed:
first what nobody uses, last what the user lets run all the time ("unrestricted" in Android's battery settings). The app
in front is only ended if the game itself would crash otherwise.

## Network (`kernel/net`)

Linux has an ordinary network card. Its other end is a NAT on sockets of the console, so the phone uses whatever Wi-Fi
the console is in. For Android it looks like a cable. `guest/wifi` answers every question about Wi-Fi with "switched
off", because many apps end without that service.

## Disk

| File in `disk/` | Contents |
|---|---|
| `root.*` | the system, read-only |
| `data.*` | the user's apps, settings and files; grows by a gigabyte when it gets full |
| `start.pak`, `apps.pak` | what the start and what every app reads, in one piece |
| `start.ani` | the start animation |

`tools/disk/phone_disk.sh` makes the disk from the official LineageOS package for the Pixel Tablet. The 87 files that
belong to Google are left out (`tools/disk/selection/proprietary.txt`), everything that needs such hardware is left out,
and our own parts are added. `tools/disk/first_start.sh` then starts the phone once on the PC, so that the first start on
the console is not the slowest one.

## Checked on the PC first

The simulator (`tools/dev/sim.sh`) runs the same code under QEMU with the console's limits: memory, number of threads and
images, speed of the card. `tools/access` finds accesses that the console would not allow, such as tagged pointers. Before
a version goes to a console, a complete run has to report `TAGGED 0 accesses`.
