try:
    f()
except NameError as e:
    print(e)
def f(a=1):
    return a
print(f())
