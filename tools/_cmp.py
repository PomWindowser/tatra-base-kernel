import os, sys
from pathlib import Path
fresh = Path(os.path.join(os.environ["TEMP"], "tboot_fresh.bin")).read_bytes()
cur = Path(sys.argv[1]).read_bytes()
print("fresh size:", len(fresh), "current:", len(cur))
n = min(len(fresh), len(cur))
diff = [i for i in range(n) if fresh[i] != cur[i]]
print("diffs:", len(diff), "first:", diff[:12])
for i in diff[:12]:
    print(f"  {i:04X}: fresh {fresh[i]:02x} cur {cur[i]:02x}")
