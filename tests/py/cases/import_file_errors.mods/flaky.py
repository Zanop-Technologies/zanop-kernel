import registry
registry.tries.append(len(registry.tries))
mark = len(registry.tries)
def get():
    return mark
registry.funcs.append(get)
if mark == 1:
    raise ValueError("first time")
