def f(*a):
    return len(a)

xs = range(130)
print(f(*xs, *xs))
