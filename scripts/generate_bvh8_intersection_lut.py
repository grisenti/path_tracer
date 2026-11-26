def generate_permutation(i):
    new_positions = []
    for j in range(7, -1, -1):
        if i & (1 << j):
            new_positions.append(j)
    for j in range(8):
        if not (i & (1 << j)):
            new_positions.append(j)
    permutation = 0
    for j in range(len(new_positions)):
        permutation |= new_positions[j] << (j * 8)
    return permutation


for i in range(256):
    print(f"tov8i({generate_permutation(i)}),")
