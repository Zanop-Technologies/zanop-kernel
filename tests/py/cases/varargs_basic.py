def count(*args):
    return len(args)

def first(a, *rest):
    return [a, rest]

def with_default(a, b=10, *rest):
    return [a, b, rest]

print(count())
print(count(1))
print(count(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12))
print(first(1))
print(first(1, 2))
print(first(1, 2, 3, 4))
print(with_default(1))
print(with_default(1, 2))
print(with_default(1, 2, 3, 4))
print(with_default(1, b=5))

def total(*nums):
    t = 0
    for n in nums:
        t = t + n
    return t

print(total(*range(1, 101)))
print(total(*[]))

def mixed(a, *args, **kw):
    return [a, args, kw]

print(mixed(1, 2, 3, x=4))
print(mixed(1))
f = lambda *a: len(a)
print(f(), f(1, 2, 3))
