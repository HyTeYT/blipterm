import random,sys,time
r=random.Random(int(sys.argv[1])); W="alpha beta /usr/local/bin error: naïve café ━━ ✓ λ→x 100% 日本 🚀 e\u0301x done (ok) [42] drwxr-xr-x".split()
sg=["\x1b[31m","\x1b[1m","\x1b[0m","\x1b[m","\x1b[38;5;208m","\x1b[0;1;34m","\x1b[42m","\x1b[4m","\x1b[39;49m","\x1b[K"]
for k in range(40):
  l="".join(r.choice(["","\t","  "])+(r.choice(sg) if r.random()<.35 else "")+r.choice(W)+" " for _ in range(r.choice([1,3,6,9,25])))
  if r.random()<.6: l+="\x1b[0m"
  if k%13==5: l="50%\r"+l
  sys.stdout.write(l+("" if k%17==3 else "\n")); sys.stdout.flush()
  if k%6==0: time.sleep(.12)
