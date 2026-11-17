# MicroPython backend

MicroPython is an optional script backend and is disabled by default. The
source is not a submodule and the build never downloads it.

To enable it, clone the pinned source into this directory and select
`CONFIG_SCRIPT_MICROPYTHON` in `menuconfig`:

```sh
git clone https://github.com/micropython/micropython.git upstream
git -C upstream checkout 647c8b96cae7e202c7a020395b7cfe65e5b8ce04
```

The pinned commit is MicroPython v1.26.1. An enabled build without
`upstream/py` stops with an error naming this URL and commit.
