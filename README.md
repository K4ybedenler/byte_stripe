## Precondition
### Update package lists and install basic build tools
```
sudo apt update && sudo apt install -y build-essential cmake
```
### Install nbdkit and its development headers
```
sudo apt install -y nbdkit libnbdkit-dev
```
### Install NBD client utilities
```
sudo apt install -y nbd-client
```

## Build
```
cmake -B build
cmake --build build
```

## Start
> size of the storage might be specified right after the exec file <br>
>
> K(k) for kilobytes <br>
> M(m) for megabytes <br>
> G(g) for gigabytes <br>

```
sudo ./build/bytestripe 300M
```

## Note
> if you want to restart you have to umount first

```
sudo umount /mnt/nbd0
```