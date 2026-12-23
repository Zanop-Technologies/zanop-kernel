# runaway recursion ends as a catchable RuntimeError, not a crash
def deep(n):
    return deep(n + 1)

try:
    deep(0)
except RuntimeError as e:
    print("caught:", e)

# a list that contains itself cannot be printed
a = [1]
a.append(a)
try:
    print(a)
except RuntimeError as e:
    print("caught:", e)
print("still running")
