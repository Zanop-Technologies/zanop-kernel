def f(a, **kwargs):
    return kwargs
print(f(1))
print(f(1, x=2, y=3))
print(f(a=1, z=9, b=8))

def g(a, b=2, **rest):
    print(a, b, rest)
g(1)
g(1, c=3)
g(1, b=5, c=3, d=4)
g(a=7, e=1)

def h(**kw):
    for k in kw:
        print(k, kw[k])
    return len(kw)
print(h())
print(h(p=1, q="two"))

k = lambda **o: o
print(k(m=1))
