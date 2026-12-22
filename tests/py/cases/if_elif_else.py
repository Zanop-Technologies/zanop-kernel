def classify(n):
    if n < 0:
        return "neg"
    elif n == 0:
        return "zero"
    elif n < 10:
        return "small"
    else:
        return "big"
print(classify(-3))
print(classify(0))
print(classify(7))
print(classify(70))
if 1:
    print("truthy")
if not 0:
    print("falsy zero")
