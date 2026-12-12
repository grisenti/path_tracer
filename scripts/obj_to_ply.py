import argparse
import os
import trimesh
from compression import zstd
import numpy as np

def file_with_ply_extension(file_name):
	pre, ext = os.path.splitext(file_name)
	return pre + '.ply'

parser = argparse.ArgumentParser()
parser.add_argument('obj_file', help='obj file to convert')
parser.add_argument('-o', '--output-file', help='output file name')
parser.add_argument('-c', '--compress', action='store_true', help='compress the result using zstd')

args = parser.parse_args()
output_file = ''
if args.output_file is not None:
	output_file = args.output_file
elif args.compress:
	output_file = file_with_ply_extension(args.obj_file) + '.zst'
else:
	output_file = file_with_ply_extension(args.obj_file)

mesh = trimesh.load(args.obj_file, force='mesh', process=False)

# by default it exports 64 bit uvs this ensures they are 32 bit
if getattr(mesh.visual, "uv", None) is not None:
    mesh.visual.vertex_attributes["uv"] = mesh.visual.uv.astype(np.float32)

ply_data = mesh.export(file_type='ply', encoding='binary')
with open(output_file, 'wb') as f:
	if args.compress:
		compressed = zstd.compress(ply_data, 10)
		f.write(compressed)
	else:
		f.write(ply_data)
