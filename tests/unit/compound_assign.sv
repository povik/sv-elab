module compound_assign_postinc(
	input logic [3:0] mask,
	output logic [3:0] slot0,
	output logic [3:0] slot1,
	output logic [1:0] final_idx
);
	logic [3:0] slots [0:1];
	logic [1:0] idx;

	always_comb begin
		slots[0] = 4'h1;
		slots[1] = 4'h2;
		idx = 2'd0;
		slots[idx++] ^= mask;
		slot0 = slots[0];
		slot1 = slots[1];
		final_idx = idx;
		assert(final_idx === 2'd1);
		assert(slot0 === (4'h1 ^ mask));
		assert(slot1 === 4'h2);
	end
endmodule

module compound_assign_preinc(
	input logic [3:0] mask,
	output logic [3:0] slot0,
	output logic [3:0] slot1,
	output logic [1:0] final_idx
);
	logic [3:0] slots [0:1];
	logic [1:0] idx;

	always_comb begin
		slots[0] = 4'h1;
		slots[1] = 4'h2;
		idx = 2'd0;
		slots[++idx] += mask;
		slot0 = slots[0];
		slot1 = slots[1];
		final_idx = idx;
		assert(final_idx === 2'd1);
		assert(slot0 === 4'h1);
		assert(slot1 === (4'h2 + mask));
	end
endmodule

typedef struct packed {
	logic [3:0] hi;
	logic [3:0] lo;
} compound_pair_t;

module compound_assign_pattern_select(
	input compound_pair_t x,
	output logic [7:0] result,
	output logic [1:0] final_idx
);
	logic [3:0] slots [0:3];
	logic [1:0] idx;

	always_comb begin
		slots[0] = 4'h1;
		slots[1] = 4'h2;
		slots[2] = 4'h3;
		slots[3] = 4'h4;
		idx = 2'd1;
		'{slots[idx++], slots[2]} += x;
		result = {slots[1], slots[2]};
		final_idx = idx;
		assert(final_idx === 2'd2);
		assert(result === (8'h23 + x));
		assert(slots[0] === 4'h1);
		assert(slots[3] === 4'h4);
	end
endmodule
