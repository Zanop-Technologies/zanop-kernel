def f(a, b=0, **kw):
    print(a, b, kw)
d = {"b": 2, "c": 3}
f(1, **d)
f(**{"a": 5})
f(1, x=2, **d)
f(1, **d, z=9)
f(1, **{})
f(a=1, **{"q": 1})
print(d)

def show(a, b):
    print(a + b)
show(**{"a": 1, "b": 2})
show(1, **{"b": 10})

# forwarding
def fwd(**k):
    return f(**k)
fwd(a=4, b=5, extra=6)
