#ifdef _WIN32
__declspec(dllexport)
#endif
int GmxTestModuleExport()
{
	return 1;
}

// Stands in for game code that still writes a float vector itself
extern "C"
#ifdef _WIN32
__declspec(dllexport)
#endif
void GmxTestModuleWriteVector(float* vector, float x, float y, float z)
{
	vector[0] = x;
	vector[1] = y;
	vector[2] = z;
}
