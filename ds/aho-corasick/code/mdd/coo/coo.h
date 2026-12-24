#pragma once

#include "../../xplat/3rdparty/json11/json11.hpp"

class Coo
{
public:  
	static Coo* Instance()
	{
		static Coo* instance = new Coo;
		return instance;
	}

    Coo()
    {
		std::string err;

        _cooDb = json11::Json::parse(_CooData, err);
        if (!err.empty())
            _cooDb = {};

        _listCountriesCoo = json11::Json::parse(_ListCountriesCoo, err);
        if (!err.empty())
            _listCountriesCoo = {};
    };

    json11::Json GetCooDb()
    {
        return _cooDb;
    }

    json11::Json GetCountryListCoo()
    {
        return _listCountriesCoo;
    }

private:
    json11::Json _cooDb;
    json11::Json _listCountriesCoo;

#include "coo_data.h"
#include "list_countries.h"

};