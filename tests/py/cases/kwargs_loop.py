def count(**kw):
    return len(kw)
total = 0
for i in range(200):
    total = total + count(a=i, b=i)
print(total)

def echo(x, **kw):
    return x
i = 0
while i < 100:
    echo(i, k=i)
    i = i + 1
print(i)
