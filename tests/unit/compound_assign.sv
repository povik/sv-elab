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

module incdec_dynamic_select(
	input logic [1:0] sel,
	output logic [3:0] prev,
	output logic [3:0] after,
	output logic [3:0] other
);
	logic [3:0] slots [0:3];

	always_comb begin
		slots[0] = 4'h1;
		slots[1] = 4'h2;
		slots[2] = 4'h3;
		slots[3] = 4'h4;
		prev = slots[sel]++;
		after = slots[sel];
		other = slots[sel ^ 2'd1];
		assert(after === (prev + 4'd1));
	end
endmodule

module incdec_side_effect_selector(
	input logic [3:0] init0,
	input logic [3:0] init1,
	output logic [3:0] prev,
	output logic [3:0] slot0,
	output logic [3:0] slot1,
	output logic [1:0] final_idx
);
	logic [3:0] slots [0:1];
	logic [1:0] idx;

	always_comb begin
		slots[0] = init0;
		slots[1] = init1;
		idx = 2'd0;
		prev = slots[idx++]++;
		slot0 = slots[0];
		slot1 = slots[1];
		final_idx = idx;
		assert(final_idx === 2'd1);
		assert(prev === init0);
		assert(slot0 === (init0 + 4'd1));
		assert(slot1 === init1);
	end
endmodule
