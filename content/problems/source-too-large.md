# The source is too large

`source` is limited to 65,536 bytes. A request body beyond about 256 KiB is refused the same way, because no valid body needs more. Split the program or remove what it does not need.
