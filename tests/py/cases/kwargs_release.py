def f(**kw):
    raise ValueError('x')

n = 0
for i in range(100):
    try:
        f(a=i)
    except ValueError:
        n = n + 1
print(n)

def g(**k):
    return k

def h():
    g(a=1)

print(h())

print(g(a=1))
print('a', 'b', **{'sep': '-', 'end': '!\n'})
