def f(*args):
    return len(args)

def g(a, *args, **kw):
    return a + len(args) + len(kw)

t = 0
i = 0
while i < 1000:
    t = t + f(i, i, i)
    t = t + g(i, 1, 2, x=1)
    i = i + 1
print(t)

def keep(*args):
    return args

kept = []
for i in range(10):
    kept.append(keep(i, i))
print(kept)

store = []
def stash(*args):
    store.append(args)

for i in range(5):
    stash(i)
print(store)

def maybe(*args):
    try:
        raise ValueError("x")
    except ValueError:
        return 1

n = 0
i = 0
while i < 500:
    n = n + maybe(i)
    i = i + 1
print(n)
