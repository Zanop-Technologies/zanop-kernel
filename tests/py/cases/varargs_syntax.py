def f(*args,):
    return args

def g(a, *args, **kw,):
    return [a, args, kw]

def h(a, b, c):
    return a + b + c

print(f(1, 2))
print(g(1, 2, x=3))
print(h(c=1, *[2, 3]))
print(h(1, *[2], c=3))
