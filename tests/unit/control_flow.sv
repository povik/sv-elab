module test_static_return(input logic a, output logic [3:0] y1, y2, y3);
	function [3:0] f1(input logic a);
		if (a)
			return 4'd1;
		return 4'd2;
	endfunction

	function [3:0] f2(input logic a);
		if (a)
			return 4'd1;
		f2 = 4'd2;
		return f2;
	endfunction

	function [3:0] f3(input logic a);
		logic [3:0] tmp;
		if (a) begin
			tmp = 4'd1;
			return tmp;
		end
		tmp = 4'd2;
		return tmp;
	endfunction

	always_comb begin
		y1 = f1(a);
		y2 = f2(a);
		y3 = f3(a);
	end

	always_comb begin
		if (^a !== 'x) begin
			assert(y1 == (a ? 4'd1 : 4'd2));
			assert(y2 == (a ? 4'd1 : 4'd2));
			assert(y3 == (a ? 4'd1 : 4'd2));
		end
	end
endmodule

module test_comb_loop_break(input logic a, output logic [3:0] y);
	always_comb begin
		for (int i = 0; i < 1; i++) begin
			if (a) begin
				y = 4'd1;
				break;
			end
			y = 4'd2;
		end
		if (^a !== 'x)
			assert(y == (a ? 4'd1 : 4'd2));
	end
endmodule

module test_static_return_more(input logic a, output logic [3:0] y4, y5, y6);
	function [3:0] f4(input logic a);
		if (a)
			return 4'd1;
		f4 = 4'd2;
	endfunction

	function [3:0] f5(input logic a);
		f5 = 4'd4;
		if (a)
			return 4'd1;
		return f5;
	endfunction

	function [3:0] f6(input logic a);
		if (a)
			f6 = 4'd1;
		else
			f6 = 4'd2;
		return f6;
	endfunction

	always_comb begin
		y4 = f4(a);
		y5 = f5(a);
		y6 = f6(a);
	end

	always_comb begin
		if (^a !== 'x) begin
			assert(y4 == (a ? 4'd1 : 4'd2));
			assert(y5 == (a ? 4'd1 : 4'd4));
			assert(y6 == (a ? 4'd1 : 4'd2));
		end
	end
endmodule

module test_comb_loop_break_local(input logic a, output logic [3:0] y);
	always_comb begin
		logic [3:0] tmp;
		for (int i = 0; i < 1; i++) begin
			if (a) begin
				tmp = 4'd1;
				break;
			end
			tmp = 4'd2;
		end
		y = tmp;
		if (^a !== 'x)
			assert(y == (a ? 4'd1 : 4'd2));
	end
endmodule

module test_comb_loop_break_module(input logic a, output logic [3:0] y);
	logic [3:0] tmp;
	always_comb begin
		for (int i = 0; i < 1; i++) begin
			if (a) begin
				tmp = 4'd1;
				break;
			end
			tmp = 4'd2;
		end
		y = tmp;
	end
	always_comb begin
		if (^a !== 'x)
			assert(y == (a ? 4'd1 : 4'd2));
	end
endmodule

module test_comb_loop_break_star(input logic a, output logic [3:0] y);
	always @(*) begin
		for (int i = 0; i < 1; i++) begin
			if (a) begin
				y = 4'd1;
				break;
			end
			y = 4'd2;
		end
		if (^a !== 'x)
			assert(y == (a ? 4'd1 : 4'd2));
	end
endmodule

module test_old_read_before_break(input logic a, b, output logic [3:0] y, z);
	always_comb begin
		logic [3:0] tmp;
		if (b)
			z = tmp;
		else
			z = 4'd0;
		for (int i = 0; i < 1; i++) begin
			if (a) begin
				tmp = 4'd1;
				break;
			end
			tmp = 4'd2;
		end
		y = tmp;
		if (^a !== 'x)
			assert(y == (a ? 4'd1 : 4'd2));
	end
endmodule

module test_background_read_direct(input logic a, b, c, output logic [3:0] y, z);
	logic [3:0] tmp;
	always_comb begin
		if (c)
			tmp = 4'd5;
		z = tmp;
		for (int i = 0; i < 1; i++) begin
			if (a) begin
				tmp = 4'd1;
				break;
			end
			tmp = 4'd2;
		end
		y = tmp;
		if (^a !== 'x && ^c !== 'x) begin
			assert(y == (a ? 4'd1 : 4'd2));
			assert(z == (c ? 4'd5 : (a ? 4'd1 : 4'd2)));
		end
	end
endmodule

module test_cfg_join_complete(input logic a, b);
	function automatic [3:0] f(input logic a, b);
		if (a) begin
			if (b)
				return 4'd1;
		end
		if (a)
			return 4'd2;
		return 4'd3;
	endfunction

	always_comb begin
		if (^a !== 'x && ^b !== 'x)
			assert(f(a, b) == (a ? (b ? 4'd1 : 4'd2) : 4'd3));
	end
endmodule

module unique_fallback_unmatched(
	input logic [1:0] s,
	input logic [3:0] a, b,
	input logic [3:0] d,
	output logic [3:0] y,
	output logic [3:0] z,
	output logic downstream
);
	logic [3:0] unaffected;

	always_comb begin
		unaffected = d;
		downstream = 1'b1;
		unique case (s)
			2'd0: y = a;
			2'd1: y = b;
		endcase
		z = unaffected;
	end

	always_comb begin
		if (^{s, a, b, d} !== 'x) begin
			// Even when s is 2 or 3 (no unique case arm taken), downstream
			// code stays reachable and an untouched variable keeps its
			// pre-case value.
			assert(z == d);
			assert(downstream == 1'b1);
		end
	end
endmodule

module unique_fallback_const_unmatched #(
	parameter logic [1:0] P = 2'd3
)(
	input logic [3:0] a, b, d,
	output logic [3:0] y, z,
	output logic downstream
);
	logic [3:0] unaffected;

	always_comb begin
		unaffected = d;
		downstream = 1'b1;
		unique case (P)
			2'd0: y = a;
			2'd1: y = b;
		endcase
		z = unaffected;
	end

	always_comb begin
		if (^{a, b, d} !== 'x) begin
			assert(z == d);
			assert(downstream == 1'b1);
		end
	end
endmodule

module case_inside_priority(input logic [3:0] x);
	logic [3:0] y;
	always_comb begin
		case (x) inside
			[4'd2:4'd5]: y = 4'd1;
			4'b11??:     y = 4'd2;
			default:     y = 4'd0;
		endcase
	end
	always_comb
		if (^x !== 'x)
			assert(y == ((x >= 2 && x <= 5) ? 4'd1 : x >= 12 ? 4'd2 : 4'd0));
endmodule

module case_inside_unique(input logic [2:0] x);
	logic [3:0] y;
	always_comb begin
		unique case (x) inside
			3'b00?:      y = 4'd1;
			3'd2, 3'd3:  y = 4'd2;
			[3'd4:3'd7]: y = 4'd3;
		endcase
	end
	always_comb
		if (^x !== 'x)
			assert(y == (x < 2 ? 4'd1 : x < 4 ? 4'd2 : 4'd3));
endmodule

module const_case #(parameter logic [1:0] P = 2'd3)
		(input logic [3:0] a, output logic [3:0] y, z);
	always_comb begin
		y = a;
		unique case (P)
			2'd0: y = ~a;
			2'd1: y = a + 1;
		endcase
		z = ~a;
	end

	always_comb
		if (^a !== 'x) begin
			assert(y == a);
			assert(z == ~a);
		end
endmodule

module const_case_function #(parameter logic [1:0] P = 2'd3) (input logic [3:0] a);
	function automatic logic [3:0] f(input logic [3:0] v);
		logic [3:0] t;
		t = v;
		unique case (P)
			2'd0: t = ~v;
			2'd1: t = v + 1;
		endcase
		return ~v;
	endfunction

	always_comb
		if (^a !== 'x)
			assert(f(a) == ~a);
endmodule

module disable_const;
	always_comb begin
		for (int i = 0; i < 2; i++)
			assert property (disable iff (1'b1) i > 5);
	end
endmodule

module disable_param #(parameter logic EN = 0) (input logic a);
	always_comb begin
		automatic logic t;
		t = a;
		assert property (disable iff (!EN) t);
	end
endmodule

module leak_sibling(input logic [3:0] k, input logic s, a, b, output logic y);
	logic x;
	always_comb begin
		case (k)
			4'd0: begin
				priority case (s) 1'b1: x = 1; endcase
				y = a;
			end
			4'd1:    begin x = 0; y = b; end
			default: begin x = 0; y = 0; end
		endcase
	end

	always_comb
		if (^{k, s, a, b} !== 'x)
			assert(y == (k == 0 ? a : k == 1 ? b : 1'b0));
endmodule

module leak_assert(input logic s, a, output logic y);
	always_comb begin
		priority case (s) 1'b1: ; endcase
		y = a;
	end

	always_comb
		if (^s !== 'x && ^a !== 'x)
			assert(y == a);
endmodule

module leak_function(input logic s, a, output logic y);
	function automatic void f(input logic s);
		priority case (s) 1'b1: ; endcase
	endfunction

	always_comb begin
		f(s);
		y = a;
	end

	always_comb
		if (^s !== 'x && ^a !== 'x)
			assert(y == a);
endmodule

module initial_if_x(output logic [3:0] y);
	logic c;
	initial begin
		if (c) y = 4'd1;
		else y = 4'd2;
	end

	always_comb
		assert(y == 4'd2);
endmodule

module unique_continue(input logic [3:0] s, input logic c, input logic [3:0] a, b, d,
		output logic [3:0] y);
	always_comb begin
		y = d;
		for (int i = 0; i < 1; i++)
			unique casez (s)
				4'b01??: y = b;
				4'b1???: begin if (c) continue; y = a; end
				default: ;
			endcase
	end

	always_comb
		if (^s !== 'x && ^c !== 'x && ^a !== 'x && ^b !== 'x && ^d !== 'x)
			assert(y == (s[3] ? (c ? d : a) : s[2] ? b : d));
endmodule

module unique_return(input logic [3:0] s, input logic c, input logic [3:0] a, b, d);
	function automatic logic [3:0] f(input logic [3:0] s, input logic c,
									 input logic [3:0] a, b, d);
		logic [3:0] r;
		r = d;
		unique casez (s)
			4'b01??: r = b;
			4'b1???: begin if (c) return 4'd9; r = a; end
			default: ;
		endcase
		return r;
	endfunction

	always_comb
		if (^s !== 'x && ^c !== 'x && ^a !== 'x && ^b !== 'x && ^d !== 'x)
			assert(f(s, c, a, b, d) == (s[3] ? (c ? 4'd9 : a) : s[2] ? b : d));
endmodule
