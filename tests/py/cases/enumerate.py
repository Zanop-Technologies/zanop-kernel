for i, x in enumerate(["a", "b", "c"]):
    print(i, x)
for i, x in enumerate(["a", "b"], 1):
    print(i, x)
print(enumerate(["z"]))
print(len(enumerate([])))
for i, ch in enumerate("hi"):
    print(i, ch)
