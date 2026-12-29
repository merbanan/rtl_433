# Security

We aim to make `rtl_433` safe to use, but it should not be assumed secure and there is no security guarantee.
The data is literally pulled from thin air: anyone with a radio sender can send fake messages or block real ones.

## Reporting a problem

Please report security problems in public, as a normal [issue](https://github.com/merbanan/rtl_433/issues)
or a [pull request](https://github.com/merbanan/rtl_433/pulls) with a fix. There is no need to report in private first.

Please include:

- the version (`rtl_433 -V`) or the commit
- the command line and options
- a small input file, or a script that creates it
- the output of the sanitizer or debugger, if you have it

Test with the current `master` if you can, the problem might be fixed already.

## What we want to know about

- Memory errors like buffer overflows, use after free, or reads of uninitialized memory
- Crashes and endless loops

This applies to everything `rtl_433` reads: radio signals, sample files, config files, and network inputs and outputs.

## What is known and expected

- Radio messages can be faked, repeated or jammed. Most sensors have no protection against this.
- Decoders can output wrong data from noise or from other devices.
  Please report it as a normal issue if it happens often.
- The output has unfiltered data. Programs that use it need to check it.
- The network inputs and outputs are for a trusted local network.
  The HTTP server listens on all interfaces by default, and anyone who can connect can change the settings.
  Use e.g. `-F http://127.0.0.1:8433` to only allow local access.
- Files are read and written without checking the path. Don't run `rtl_433` with `sudo`.

## Versions

Fixes are made on `master` and are part of the next release. Older releases don't get updates.
