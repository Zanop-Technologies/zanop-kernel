def f(*a, **k):
    return 1

def mk(**k):
    return k

keep = []
n = 0
while n < 32:
    keep.append(mk(a=n))
    n = n + 1

caught = 0
i = 0
while i < 200:
    try:
        f(1, 2, x=3)
    except MemoryError:
        caught = caught + 1
    i = i + 1
print(caught > 0)
keep = []
print(len([1, 2, 3]))
j = 0
ok = []
while j < 60:
    ok.append([j])
    j = j + 1
print(len(ok))
