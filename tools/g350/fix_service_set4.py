#!/usr/bin/env python3
"""Service draws (blit/dump/counter/menu/rect) use the default pipeline layout, whose set 4 is the
ring *storage image*; binding the texel/SSBO set left by the last guest draw there is a descriptor
type mismatch and Mali faults. Bind the image set for those, keep ssbo_bound for guest draws.
"""
import re
import sys

p = sys.argv[1]
s = open(p, encoding='utf-8').read()
old = "    if (ssbo_bound) list->setGraphicsDescriptorSet(ssbo_bound, 4);"
new = "    if (RenderDescriptorSet* ring = RingSet()) list->setGraphicsDescriptorSet(ring, 4);"
n = s.count(old)
s = s.replace(old, new)
open(p, 'w', encoding='utf-8').write(s)
print('service binds fixed:', n)
