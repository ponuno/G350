#version 450
// Suppress the RGB write immediately after the detailed scene resolve.
void main() { discard; }
