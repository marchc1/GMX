#!/usr/bin/env python3
"""Finds functions of the stripped 64-bit Linux server binaries by their names in the 32-bit ones of the same build.

The dedicated server's 32-bit .so files (bin/, garrysmod/bin/) keep full symbol tables; the 64-bit ones
(bin/linux64/, garrysmod/bin/linux64/) only exports. A function is matched by what both builds keep:
the strings it uses and the imports it calls. A virtual is matched by its vtable slot, which is the same in both.

Needs capstone and pyelftools.

  linux_sites.py SRCDS find engine 'CGameServer::SpawnServer'
  linux_sites.py SRCDS vslot server CServerGameDLL GameFrame
  linux_sites.py SRCDS calls32 engine 'SV_Frame(bool)'
  linux_sites.py SRCDS calls64 engine 0x123450
  linux_sites.py SRCDS dis64 engine 0x123450 [count]
  linux_sites.py SRCDS sym32 engine 'SpawnServer'
  linux_sites.py SRCDS vtable server CServerGameDLL [filter]   every slot of every base: 32-bit name, 64-bit address
  linux_sites.py SRCDS sig engine 0x123450 [at]                 a unique pattern for the 64-bit code at an address
  linux_sites.py SRCDS find64 engine '48 8B 05 ?? ?? ?? ??'     where a pattern matches in the 64-bit code
"""

import bisect
import collections
import functools
import pathlib
import sys

import capstone
from capstone import x86_const
from elftools.elf.elffile import ELFFile
from elftools.elf.sections import SymbolTableSection
from elftools.elf.relocation import RelocationSection

MODULES = {
	'engine': ('bin/engine_srv.so', 'bin/linux64/engine_srv.so'),
	'server': ('garrysmod/bin/server_srv.so', 'garrysmod/bin/linux64/server_srv.so'),
	'vphysics': ('bin/vphysics_srv.so', 'bin/linux64/vphysics_srv.so'),
	'lua_shared': ('garrysmod/bin/lua_shared_srv.so', 'garrysmod/bin/linux64/lua_shared_srv.so'),
	'dedicated': ('bin/dedicated_srv.so', 'bin/linux64/dedicated_srv.so'),
	'filesystem_stdio': ('bin/dedicated_srv.so', 'bin/linux64/dedicated_srv.so'),
}


def demangle(name):
	import subprocess
	return subprocess.run(['c++filt'], input=name, capture_output=True, text=True).stdout.strip()


class Binary:
	def __init__(self, path):
		self.path = path
		self.data = path.read_bytes()
		self.elf = ELFFile(open(path, 'rb'))
		self.bits = self.elf.elfclass
		self.segments = [(s['p_vaddr'], s['p_memsz'], s['p_offset'], s['p_filesz']) for s in self.elf.iter_segments() if s['p_type'] == 'PT_LOAD']
		text = self.elf.get_section_by_name('.text')
		self.text = (text['sh_addr'], text['sh_addr'] + text['sh_size'])
		self.symbols = {}
		self.functions = {}
		for section in self.elf.iter_sections():
			if isinstance(section, SymbolTableSection):
				for symbol in section.iter_symbols():
					if symbol['st_value'] and symbol.name:
						self.symbols.setdefault(symbol.name, symbol['st_value'])
						if symbol['st_info']['type'] == 'STT_FUNC' and symbol['st_size']:
							self.functions[symbol['st_value']] = (symbol['st_value'] + symbol['st_size'], symbol.name)
		self.plt = self.read_plt()
		if self.bits == 64 or not self.functions:
			self.functions_from_eh_frame()
		self.starts = sorted(self.functions)
		self.got = self.symbols.get('_GLOBAL_OFFSET_TABLE_') or self.section_start('.got.plt')
		self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64 if self.bits == 64 else capstone.CS_MODE_32)
		self.md.detail = True

	def section_start(self, name):
		section = self.elf.get_section_by_name(name)
		return section['sh_addr'] if section else None

	def offset(self, address):
		for vaddr, memsz, offset, filesz in self.segments:
			if vaddr <= address < vaddr + filesz:
				return offset + address - vaddr
		return None

	def read(self, address, size):
		offset = self.offset(address)
		return None if offset is None else self.data[offset:offset + size]

	def pointer(self, address):
		raw = self.read(address, self.bits // 8)
		value = int.from_bytes(raw, 'little') if raw else 0
		return value or self.relocated.get(address, 0)

	@functools.cached_property
	def relocated(self):
		"""Pointers the file leaves 0 for the loader: R_*_RELATIVE addends and symbol relocations"""
		values = {}
		for section in self.elf.iter_sections():
			if not isinstance(section, RelocationSection):
				continue
			symbols = self.elf.get_section(section['sh_link'])
			for relocation in section.iter_relocations():
				if relocation.is_RELA():
					addend = relocation['r_addend']
				else:
					raw = self.read(relocation['r_offset'], self.bits // 8)
					addend = int.from_bytes(raw, 'little') if raw else 0
				kind = relocation['r_info_type']
				if kind in (8, 37) and self.bits == 64 or kind == 8 and self.bits == 32:
					values[relocation['r_offset']] = addend
				elif relocation['r_info_sym'] and isinstance(symbols, SymbolTableSection):
					symbol = symbols.get_symbol(relocation['r_info_sym'])
					if symbol['st_value']:
						values[relocation['r_offset']] = symbol['st_value'] + (addend if self.bits == 64 else 0)
		return values

	def read_plt(self):
		"""PLT stub address -> imported name"""
		stubs = {}
		dynsym = self.elf.get_section_by_name('.dynsym')
		for name in ('.rela.plt', '.rel.plt'):
			relocations = self.elf.get_section_by_name(name)
			if not relocations:
				continue
			slots = {r['r_offset']: dynsym.get_symbol(r['r_info_sym']).name for r in relocations.iter_relocations()}
			for plt_name in ('.plt', '.plt.sec'):
				plt = self.elf.get_section_by_name(plt_name)
				if not plt:
					continue
				md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64 if self.bits == 64 else capstone.CS_MODE_32)
				md.detail = True
				got = self.section_start('.got.plt')
				for insn in md.disasm(plt.data(), plt['sh_addr']):
					if insn.mnemonic != 'jmp' or not insn.operands or insn.operands[0].type != x86_const.X86_OP_MEM:
						continue
					mem = insn.operands[0].mem
					if mem.base == x86_const.X86_REG_RIP:
						slot = insn.address + insn.size + mem.disp
					elif mem.base == 0:
						slot = mem.disp
					else:
						slot = got + mem.disp
					if slot in slots:
						stub = insn.address & ~0xF if plt_name == '.plt' else insn.address - (insn.address - plt['sh_addr']) % 16
						stubs[stub] = slots[slot]
		return stubs

	def functions_from_eh_frame(self):
		eh = self.elf.get_section_by_name('.eh_frame')
		if not eh:
			return
		from elftools.dwarf.callframe import FDE
		for entry in self.elf.get_dwarf_info().EH_CFI_entries():
			if isinstance(entry, FDE):
				start = entry['initial_location']
				self.functions.setdefault(start, (start + entry['address_range'], None))

	def function_at(self, address):
		index = bisect.bisect_right(self.starts, address) - 1
		if index < 0:
			return None
		start = self.starts[index]
		end, name = self.functions[start]
		return start if address < end else None

	def string_at(self, address):
		raw = self.read(address, 256)
		if not raw:
			return None
		end = raw.find(b'\0')
		if end < 4:
			return None
		text = raw[:end]
		if all(32 <= c < 127 or c in (9, 10) for c in text):
			return text.decode()
		return None

	@functools.lru_cache(maxsize=None)
	def instructions(self, start):
		end, _ = self.functions[start]
		code = self.read(start, end - start) or b''
		return list(self.md.disasm(code, start))

	@functools.lru_cache(maxsize=None)
	def features(self, start):
		"""Strings referenced, imports called, and direct calls in order"""
		strings, imports, calls = [], [], []
		got_registers = set()
		for insn in self.instructions(start):
			if insn.mnemonic == 'call' and insn.operands and insn.operands[0].type == x86_const.X86_OP_IMM:
				target = insn.operands[0].imm
				if target in self.plt:
					imports.append(self.plt[target])
				calls.append(target)
				# __x86.get_pc_thunk.reg: the register holds the GOT after the following add
				name = self.functions.get(target, (0, None))[1] or ''
				if name.startswith('__x86.get_pc_thunk.'):
					got_registers.add('e' + name.rsplit('.', 1)[1])
			for operand in insn.operands:
				if operand.type == x86_const.X86_OP_MEM:
					mem = operand.mem
					if mem.base == x86_const.X86_REG_RIP:
						address = insn.address + insn.size + mem.disp
					elif mem.base and self.bits == 32 and insn.reg_name(mem.base) in got_registers and self.got:
						address = self.got + mem.disp
					else:
						continue
					text = self.string_at(address)
					if text:
						strings.append(text)
				elif operand.type == x86_const.X86_OP_IMM and self.bits == 32 and insn.mnemonic == 'push':
					text = self.string_at(operand.imm)
					if text:
						strings.append(text)
		return strings, imports, calls

	@functools.cached_property
	def by_string(self):
		index = collections.defaultdict(set)
		for start in self.starts:
			for text in set(self.features(start)[0]):
				index[text].add(start)
		return index


class Pair:
	def __init__(self, root, module):
		old, new = MODULES[module]
		self.old = Binary(root / old)
		self.new = Binary(root / new)

	def symbol32(self, pattern):
		found = [(start, name) for start, (end, name) in self.old.functions.items() if name and pattern in demangle(name)]
		return sorted(found, key=lambda item: len(item[1]))

	def candidates(self, start32):
		strings, imports, _ = self.old.features(start32)
		scores = collections.Counter()
		for text in set(strings):
			holders = self.new.by_string.get(text, ())
			for start in holders:
				scores[start] += 1.0 / len(holders)
		for start in list(scores):
			_, new_imports, _ = self.new.features(start)
			shared = len(set(imports) & set(new_imports))
			scores[start] += 0.25 * shared
		return scores.most_common(5), len(set(strings))


def vtable64(binary, class_name):
	mangled = f'{len(class_name)}{class_name}'.encode() + b'\0'
	for vaddr, memsz, offset, filesz in binary.segments:
		chunk = binary.data[offset:offset + filesz]
		at = chunk.find(mangled)
		while at != -1:
			if at == 0 or chunk[at - 1] == 0:
				name = vaddr + at
				for typeinfo, value in binary.relocated.items():
					if value == name:
						for vtable, target in binary.relocated.items():
							if target == typeinfo - 8 and binary.pointer(vtable - 8) == 0:
								return vtable + 8
			at = chunk.find(mangled, at + 1)
	return None


def wildcard_mask(binary, start, length):
	"""The bytes of the code from start, with what moves between builds (rip offsets, call/jmp targets) as None"""
	raw = binary.read(start, length + 16)
	out = []
	at = start
	for insn in binary.md.disasm(raw, start):
		if at >= start + length:
			break
		data = list(insn.bytes)
		wild = set()
		for operand in insn.operands:
			if operand.type == x86_const.X86_OP_MEM and operand.mem.base == x86_const.X86_REG_RIP:
				wild.update(range(insn.disp_offset, insn.disp_offset + insn.disp_size))
			if operand.type == x86_const.X86_OP_IMM and insn.group(capstone.CS_GRP_BRANCH_RELATIVE) and insn.imm_size == 4:
				wild.update(range(insn.imm_offset, insn.imm_offset + 4))
		out.extend(None if i in wild else b for i, b in enumerate(data))
		at += insn.size
	return out


def search(binary, pattern):
	text = binary.read(binary.text[0], binary.text[1] - binary.text[0])
	first = next(i for i, b in enumerate(pattern) if b is not None)
	key = bytes(b for b in pattern[first:] if True) if all(b is not None for b in pattern[first:]) else None
	hits = []
	lead = pattern[first]
	at = text.find(bytes([lead]))
	while at != -1:
		begin = at - first
		if begin >= 0 and all(b is None or text[begin + i] == b for i, b in enumerate(pattern)):
			hits.append(binary.text[0] + begin)
		at = text.find(bytes([lead]), at + 1)
	return hits


def format_pattern(pattern):
	return ' '.join('??' if b is None else f'{b:02X}' for b in pattern)


def parse_pattern(text):
	return [None if t in ('?', '??') else int(t, 16) for t in text.split()]


def main():
	root = pathlib.Path(sys.argv[1])
	command = sys.argv[2]
	pair = Pair(root, sys.argv[3])
	if command == 'sym32':
		for start, name in pair.symbol32(sys.argv[4])[:20]:
			print(f'{start:#x} {demangle(name)}')
	elif command == 'find':
		for start, name in pair.symbol32(sys.argv[4])[:3]:
			found, count = pair.candidates(start)
			print(f'{demangle(name)} at {start:#x} ({count} strings):')
			for address, score in found:
				print(f'  {address:#x} score {score:.2f}')
	elif command == 'calls32':
		start, name = pair.symbol32(sys.argv[4])[0]
		print(demangle(name))
		for target in pair.old.features(start)[2]:
			label = pair.old.plt.get(target) or pair.old.functions.get(target, (0, None))[1] or hex(target)
			print('  ', demangle(label))
	elif command == 'calls64':
		start = int(sys.argv[4], 0)
		for target in pair.new.features(start)[2]:
			print('  ', pair.new.plt.get(target) or hex(target))
	elif command == 'dis64':
		start = int(sys.argv[4], 0)
		count = int(sys.argv[5]) if len(sys.argv) > 5 else 40
		code = pair.new.read(start, count * 15)
		for insn in list(pair.new.md.disasm(code, start))[:count]:
			print(f'{insn.address:#x}: {insn.bytes.hex(" ")}  {insn.mnemonic} {insn.op_str}')
	elif command == 'vtable':
		class_name = sys.argv[4]
		wanted = sys.argv[5] if len(sys.argv) > 5 else ''
		vtable = pair.old.symbols.get(f'_ZTV{len(class_name)}{class_name}')
		if not vtable:
			sys.exit(f'no 32-bit vtable for {class_name}')
		new = vtable64(pair.new, class_name)
		if not new:
			sys.exit(f'no 64-bit vtable for {class_name}')
		# both groups start with offset-to-top and typeinfo; entries line up one to one. A base's part starts with its
		# own offset-to-top (minus its offset) and the same typeinfo
		typeinfo = pair.old.pointer(vtable + 4)
		base, slot, i = 0, 0, 2
		while i < 1200:
			old_value = pair.old.pointer(vtable + i * 4)
			new_value = pair.new.pointer(new - 16 + i * 8)
			if pair.old.pointer(vtable + (i + 1) * 4) == typeinfo and old_value >= 1 << 31:
				base, slot = -(new_value - (1 << 64)), 0
				print(f'-- base at {(1 << 32) - old_value:#x} in 32-bit, {base:#x} in 64-bit')
				i += 2
				continue
			name = pair.old.functions.get(old_value, (0, None))[1]
			if not name and pair.old.function_at(old_value) is None and old_value not in pair.old.plt:
				break
			pretty = demangle(name) if name else hex(old_value)
			if wanted in pretty:
				print(f'base {base:#x} slot {slot}: {pretty} -> {new_value:#x}')
			slot += 1
			i += 1
	elif command == 'sig':
		start = int(sys.argv[4], 0)
		at = int(sys.argv[5], 0) if len(sys.argv) > 5 else start
		for length in range(16, 160, 4):
			pattern = wildcard_mask(pair.new, at, length)
			while pattern and pattern[-1] is None:
				pattern.pop()
			hits = search(pair.new, pattern)
			if len(hits) == 1:
				print(f'site {start:#x}, pattern at {at - start:#x}, {len(pattern)} bytes:')
				print(format_pattern(pattern))
				break
		else:
			print(f'not unique within 160 bytes ({len(hits)} matches)')
	elif command == 'find64':
		pattern = parse_pattern(sys.argv[4])
		for hit in search(pair.new, pattern)[:20]:
			print(f'{hit:#x} in function {pair.new.function_at(hit) or 0:#x}')
	elif command == 'vslot':
		class_name, method = sys.argv[4], sys.argv[5]
		vtable = pair.old.symbols.get(f'_ZTV{len(class_name)}{class_name}')
		if not vtable:
			sys.exit(f'no 32-bit vtable for {class_name}')
		functions = vtable + 8
		new = vtable64(pair.new, class_name)
		for slot in range(400):
			target = pair.old.pointer(functions + slot * 4)
			name = pair.old.functions.get(target, (0, None))[1]
			if not name:
				if target == 0 or pair.old.function_at(target) is None:
					break
				continue
			pretty = demangle(name)
			if method in pretty:
				address = pair.new.pointer(new + slot * 8) if new else None
				print(f'slot {slot}: {pretty} -> 64-bit {address:#x}' if address else f'slot {slot}: {pretty}')


if __name__ == '__main__':
	main()
