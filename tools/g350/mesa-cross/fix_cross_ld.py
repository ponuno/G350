p = '/home/vasya/mesa/cross-aarch64-3.txt'
s = open(p).read()
s = s.replace("-mtune=cortex-a35', '-fuse-ld=lld', '-DHAVE_STRUCT_TIMESPEC']",
              "-mtune=cortex-a35', '-DHAVE_STRUCT_TIMESPEC']")
open(p, 'w').write(s)
print(s)
