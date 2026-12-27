import both, only, math
print(both.where)
print(only.where)
print(only)
print(math)
try:
    import a
except ImportError as e:
    print(e)
