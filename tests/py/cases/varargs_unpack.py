def show(*args):
    return args

def add3(a, b, c):
    return a + b + c

xs = [1, 2, 3]
print(show(*xs))
print(show(0, *xs))
print(show(*xs, 4))
print(show(0, *xs, 4, *xs))
print(add3(*xs))
print(add3(1, *[2, 3]))
print(show(*[]))
print(len(show(*range(200))))
print(max(*xs))
print(add3(*[1, 2], **{"c": 3}))
