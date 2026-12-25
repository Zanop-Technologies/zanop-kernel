def keep(*args):
    return args

kept = []
for i in range(100):
    kept.append(keep(i))
print("unreachable")
