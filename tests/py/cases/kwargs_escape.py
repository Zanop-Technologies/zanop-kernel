saved = []
def keep(**kw):
    saved.append(kw)
    return kw
r = keep(a=1)
for i in range(20):
    keep(n=i)
print(r)
print(len(saved))
print(saved[0], saved[19])
