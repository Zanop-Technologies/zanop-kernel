zero = lambda: 0
one = lambda x: x + 1
many = lambda a, b, c: a * b + c
print(zero(), one(4), many(2, 3, 4))

add = lambda x, y: x + y
print(add(3, 4))

def apply(f, v):
    return f(v)
print(apply(lambda n: n * n, 7))

fs = [lambda x: x + 1, lambda x: x * 10]
print(fs[0](1), fs[1](2))
d = {"k": lambda x: x - 1}
print(d["k"](10))

print((lambda x: x * 2)(3))

def make():
    return lambda x: x + 100
print(make()(1))

dflt = lambda a, b=5: a + b
print(dflt(1), dflt(1, 2))
print(lambda: 0)
print((lambda f: f(2))(lambda z: z + z))
