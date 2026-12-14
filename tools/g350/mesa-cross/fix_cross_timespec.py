p = '/home/vasya/mesa/cross-aarch64-3.txt'
s = open(p).read()
if 'HAVE_STRUCT_TIMESPEC' not in s:
    s = s.replace("-fuse-ld=lld']", "-fuse-ld=lld', '-DHAVE_STRUCT_TIMESPEC']")
open(p, 'w').write(s)
print(s)
