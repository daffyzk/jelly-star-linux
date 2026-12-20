# Recovery

What worked on the first phone when a kernel did not boot. Everything here needs the backup from
[install.md](install.md) step 1 (`private/dump/mtk`) and mtkclient (`tools/setup-mtkclient.sh`).

## A kernel hangs or the screen stays black

Linux cannot be reached, and Volume Up + Power did not open the bootloader menu on the first phone
(it booted the broken kernel again). mtkclient talks to the boot ROM before any of that runs, so
write a known-good boot image with it:

```sh
tools/mtk --stock multi "w boot_a out/<known good>.img;reset"
```

Start the command first. Then hold the power button for about 15 seconds and release it: the phone
powers on by itself, the preloader connects, and the write takes a few seconds. The `reset` at the
end may report an error; the phone boots anyway.

Keep a copy of each boot image that worked (`cp out/boot-jellystar.img out/boot-<what>-good.img`).

## Logo and orange-state screen, then a restart every ~55 seconds

A hang that ends in a watchdog reset makes the preloader enter MediaTek's crash-dump mode
(AEE-LK). It looks like the normal logo, then the phone resets, and it keeps doing that **even
after a good Linux image is written back**.

The way out is one boot of stock Android, which clears the crash state:

```sh
tools/mtk --stock multi "w boot_a private/dump/mtk/parts/boot_a.bin;reset"
```

After Android has booted once, write the Linux image again (fastboot or mtkclient).

To avoid it while testing risky drivers by hand: run `printf V > /dev/watchdog0` first. That
stops the watchdog, so a hang stays a hang instead of becoming a reset into crash-dump mode.

## Reading what went wrong

The kernel log of the last crash usually survives in MediaTek's `expdb` partition. Read it with
mtkclient and search it:

```sh
tools/mtk --stock r expdb private/expdb-now.bin
strings -n 8 private/expdb-now.bin | grep -E "Unable to handle|Internal error|Kernel panic|pc :"
```

That is how the first display hang was found (a NULL dereference in `mtk_mutex_get`), after
several guesses had failed.

## Back to Android

```sh
fastboot flash boot_a private/dump/mtk/parts/boot_a.bin
fastboot -w                      # formats userdata for android again (erases linux)
fastboot reboot
```

`super`, `vendor_boot`, `dtbo` and the rest of slot A are never touched by this port, so these
two steps are all that is needed.
